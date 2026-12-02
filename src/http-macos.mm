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

#import <Foundation/Foundation.h>

#include <atomic>
#include <condition_variable>
#include <mutex>

namespace stormclip {

    namespace {

        constexpr size_t kMaxResponseBytes = 256 * 1024;
        constexpr double kTimeoutSeconds = 15.0;

        std::mutex gMutex;
        std::condition_variable gCv;
        NSURLSession *gSession = nil;
        int gInFlight = 0;
        bool gShuttingDown = false;

        bool isAllowedUrl(const std::string &url)
        {
            return url.rfind("https://", 0) == 0 || url.rfind("http://127.0.0.1", 0) == 0 ||
                   url.rfind("http://localhost", 0) == 0;
        }

        NSURLSession *ensureSessionLocked()
        {
            if (!gSession) {
                NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
                cfg.timeoutIntervalForRequest = kTimeoutSeconds;
                cfg.timeoutIntervalForResource = kTimeoutSeconds * 2.0;
                cfg.HTTPShouldSetCookies = NO;
                cfg.HTTPCookieAcceptPolicy = NSHTTPCookieAcceptPolicyNever;
                gSession = [NSURLSession sessionWithConfiguration:cfg];
            }
            return gSession;
        }

    }  // namespace

    void httpSend(HttpRequest request, HttpCallback onDone)
    {
        if (!isAllowedUrl(request.url)) {
            if (onDone)
                onDone({0, {}, "Refused non-HTTPS URL"});
            return;
        }

        @autoreleasepool {
            NSURLSession *session = nil;
            {
                std::lock_guard<std::mutex> lock(gMutex);
                if (gShuttingDown) {
                    if (onDone)
                        onDone({0, {}, "Plugin shutting down"});
                    return;
                }
                session = ensureSessionLocked();
                ++gInFlight;
            }

            NSString *urlStr = [NSString stringWithUTF8String:request.url.c_str()];
            NSURL *nsUrl = urlStr ? [NSURL URLWithString:urlStr] : nil;
            if (!nsUrl) {
                {
                    std::lock_guard<std::mutex> lock(gMutex);
                    --gInFlight;
                    gCv.notify_all();
                }
                if (onDone)
                    onDone({0, {}, "Invalid URL"});
                return;
            }

            NSMutableURLRequest *nsReq = [NSMutableURLRequest requestWithURL:nsUrl];
            nsReq.HTTPMethod = [NSString stringWithUTF8String:request.method.c_str()];
            nsReq.timeoutInterval = kTimeoutSeconds;
            [nsReq setValue:@"application/json" forHTTPHeaderField:@"Accept"];
            [nsReq setValue:@"StormClip-OBS/0.2.0" forHTTPHeaderField:@"User-Agent"];
            if (!request.bearerToken.empty()) {
                std::string auth = "Bearer " + request.bearerToken;
                [nsReq setValue:[NSString stringWithUTF8String:auth.c_str()] forHTTPHeaderField:@"Authorization"];
            }
            if (!request.body.empty()) {
                [nsReq setValue:@"application/json" forHTTPHeaderField:@"Content-Type"];
                nsReq.HTTPBody = [NSData dataWithBytes:request.body.data() length:request.body.size()];
            }

            auto cb = std::make_shared<HttpCallback>(std::move(onDone));
            NSURLSessionDataTask *task = [session
                dataTaskWithRequest:nsReq completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
                    HttpResponse result;
                    if (error) {
                        NSString *desc = error.localizedDescription;
                        result.error = desc ? desc.UTF8String : "Network error";
                    } else if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
                        auto *httpResp = (NSHTTPURLResponse *) response;
                        result.status = static_cast<int>(httpResp.statusCode);
                        if (data && data.length > 0) {
                            const size_t len = std::min<size_t>(data.length, kMaxResponseBytes);
                            result.body.assign(static_cast<const char *>(data.bytes), len);
                        }
                    } else {
                        result.error = "Unexpected response";
                    }

                    bool deliver = false;
                    {
                        std::lock_guard<std::mutex> lock(gMutex);
                        deliver = !gShuttingDown;
                    }
                    if (deliver && cb && *cb)
                        (*cb)(std::move(result));

                    {
                        std::lock_guard<std::mutex> lock(gMutex);
                        --gInFlight;
                        gCv.notify_all();
                    }
                }];
            [task resume];
        }
    }

    void httpInit()
    {
        std::lock_guard<std::mutex> lock(gMutex);
        gShuttingDown = false;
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
            }
            if (session)
                [session invalidateAndCancel];

            std::unique_lock<std::mutex> lock(gMutex);
            gCv.wait_for(lock, std::chrono::seconds(3), []() {
                return gInFlight == 0;
            });
        }
    }

}  // namespace stormclip
