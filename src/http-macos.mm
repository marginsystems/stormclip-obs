/*
StormClip for OBS Studio
Copyright (C) 2026 Mergestorm, Inc. <contact@mergestorm.ai>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include "http.hpp"

#include "api-model.hpp"

#import <Foundation/Foundation.h>

#include <condition_variable>
#include <map>
#include <mutex>

namespace {

    constexpr size_t kMaxResponseBytes = 256 * 1024;
    constexpr double kTimeoutSeconds = 15.0;

    struct TaskState {
        stormclip::HttpCallback callback;
        std::string body;
        int status = 0;
        bool overflow = false;
    };

    std::mutex gMutex;
    std::condition_variable gCv;
    NSURLSession *gSession = nil;
    id<NSURLSessionDataDelegate> gDelegate = nil;
    std::map<NSUInteger, TaskState> gTasks;
    int gInFlight = 0;
    bool gShuttingDown = false;

}  // namespace

@interface StormClipHttpDelegate : NSObject <NSURLSessionDataDelegate>
@end

@implementation StormClipHttpDelegate

- (void)URLSession:(NSURLSession *)session
              dataTask:(NSURLSessionDataTask *)dataTask
    didReceiveResponse:(NSURLResponse *)response
     completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler
{
    (void) session;
    bool allow = true;
    if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
        auto *httpResp = (NSHTTPURLResponse *) response;
        const long long expected = httpResp.expectedContentLength;
        std::lock_guard<std::mutex> lock(gMutex);
        auto it = gTasks.find(dataTask.taskIdentifier);
        if (it != gTasks.end()) {
            it->second.status = static_cast<int>(httpResp.statusCode);
            if (expected > 0 && static_cast<size_t>(expected) > kMaxResponseBytes) {
                it->second.overflow = true;
                allow = false;
            }
        }
    }
    completionHandler(allow ? NSURLSessionResponseAllow : NSURLSessionResponseCancel);
}

- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)dataTask didReceiveData:(NSData *)data
{
    (void) session;
    if (!data || data.length == 0)
        return;
    bool cancel = false;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        auto it = gTasks.find(dataTask.taskIdentifier);
        if (it != gTasks.end()) {
            if (it->second.body.size() + data.length > kMaxResponseBytes) {
                it->second.overflow = true;
                it->second.body.clear();
                cancel = true;
            } else {
                it->second.body.append(static_cast<const char *>(data.bytes), data.length);
            }
        }
    }
    if (cancel)
        [dataTask cancel];
}

- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error
{
    (void) session;
    stormclip::HttpCallback cb;
    stormclip::HttpResponse result;
    bool deliver = false;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        auto it = gTasks.find(task.taskIdentifier);
        if (it != gTasks.end()) {
            cb = std::move(it->second.callback);
            result.status = it->second.status;
            result.body = std::move(it->second.body);
            if (it->second.overflow) {
                result.status = 0;
                result.body.clear();
                result.error = "Response too large";
            } else if (error) {
                NSString *desc = error.localizedDescription;
                result.status = 0;
                result.body.clear();
                result.error = desc ? desc.UTF8String : "Network error";
            }
            gTasks.erase(it);
        }
        deliver = !gShuttingDown;
    }

    if (deliver && cb)
        cb(std::move(result));

    {
        std::lock_guard<std::mutex> lock(gMutex);
        --gInFlight;
        gCv.notify_all();
    }
}

@end

namespace stormclip {

    namespace {

        NSURLSession *ensureSessionLocked()
        {
            if (!gSession) {
                NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
                cfg.timeoutIntervalForRequest = kTimeoutSeconds;
                cfg.timeoutIntervalForResource = kTimeoutSeconds * 2.0;
                cfg.HTTPShouldSetCookies = NO;
                cfg.HTTPCookieAcceptPolicy = NSHTTPCookieAcceptPolicyNever;
                gDelegate = [[StormClipHttpDelegate alloc] init];
                gSession = [NSURLSession sessionWithConfiguration:cfg delegate:gDelegate delegateQueue:nil];
            }
            return gSession;
        }

    }  // namespace

    void httpInit()
    {
        std::lock_guard<std::mutex> lock(gMutex);
        gShuttingDown = false;
    }

    void httpSend(HttpRequest request, HttpCallback onDone)
    {
        if (!isAllowedApiUrl(request.url)) {
            if (onDone)
                onDone({0, {}, "Refused non-HTTPS URL"});
            return;
        }

        @autoreleasepool {
            NSString *urlStr = [NSString stringWithUTF8String:request.url.c_str()];
            NSURL *nsUrl = urlStr ? [NSURL URLWithString:urlStr] : nil;
            if (!nsUrl) {
                if (onDone)
                    onDone({0, {}, "Invalid URL"});
                return;
            }

            NSMutableURLRequest *nsReq = [NSMutableURLRequest requestWithURL:nsUrl];
            nsReq.HTTPMethod = [NSString stringWithUTF8String:request.method.c_str()];
            nsReq.timeoutInterval = kTimeoutSeconds;
            [nsReq setValue:@"application/json" forHTTPHeaderField:@"Accept"];
            [nsReq setValue:@"StormClip-OBS/0.2.1" forHTTPHeaderField:@"User-Agent"];
            if (!request.bearerToken.empty()) {
                std::string auth = "Bearer " + request.bearerToken;
                [nsReq setValue:[NSString stringWithUTF8String:auth.c_str()] forHTTPHeaderField:@"Authorization"];
            }
            if (!request.body.empty()) {
                [nsReq setValue:@"application/json" forHTTPHeaderField:@"Content-Type"];
                nsReq.HTTPBody = [NSData dataWithBytes:request.body.data() length:request.body.size()];
            }

            NSURLSessionDataTask *task = nil;
            bool rejected = false;
            {
                std::lock_guard<std::mutex> lock(gMutex);
                if (gShuttingDown) {
                    rejected = true;
                } else {
                    NSURLSession *session = ensureSessionLocked();
                    task = [session dataTaskWithRequest:nsReq];
                    TaskState state;
                    state.callback = std::move(onDone);
                    gTasks[task.taskIdentifier] = std::move(state);
                    ++gInFlight;
                }
            }
            if (rejected) {
                if (onDone)
                    onDone({0, {}, "Plugin shutting down"});
                return;
            }
            [task resume];
        }
    }

    void httpShutdown()
    {
        @autoreleasepool {
            NSURLSession *session = nil;
            {
                std::lock_guard<std::mutex> lock(gMutex);
                gShuttingDown = true;
                session = gSession;
                gSession = nil;
                gDelegate = nil;
            }
            if (session)
                [session invalidateAndCancel];

            std::unique_lock<std::mutex> lock(gMutex);
            gCv.wait(lock, []() {
                return gInFlight == 0;
            });
        }
    }

}  // namespace stormclip
