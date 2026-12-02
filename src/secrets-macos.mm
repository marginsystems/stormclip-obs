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

#include "secrets.hpp"

#import <Foundation/Foundation.h>
#import <Security/Security.h>

namespace stormclip {

    namespace {

        NSString *const kService = @"live.stormclip.obsplugin";
        NSString *const kAccount = @"api-key";

        NSMutableDictionary *baseQuery()
        {
            return [@ {
                (__bridge id) kSecClass: (__bridge id) kSecClassGenericPassword,
                (__bridge id) kSecAttrService: kService,
                (__bridge id) kSecAttrAccount: kAccount,
            } mutableCopy];
        }

    }  // namespace

    std::string loadApiKey()
    {
        @autoreleasepool {
            NSMutableDictionary *query = baseQuery();
            query[(__bridge id) kSecReturnData] = @YES;
            query[(__bridge id) kSecMatchLimit] = (__bridge id) kSecMatchLimitOne;

            CFTypeRef result = nullptr;
            const OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef) query, &result);
            if (status != errSecSuccess || !result)
                return {};

            NSData *data = (__bridge_transfer NSData *) result;
            if (![data isKindOfClass:[NSData class]] || data.length == 0)
                return {};
            return std::string(static_cast<const char *>(data.bytes), data.length);
        }
    }

    bool saveApiKey(const std::string &apiKey)
    {
        if (apiKey.empty())
            return clearApiKey();

        @autoreleasepool {
            NSData *value = [NSData dataWithBytes:apiKey.data() length:apiKey.size()];
            NSMutableDictionary *query = baseQuery();
            NSDictionary *update = @ {(__bridge id) kSecValueData: value};

            OSStatus status = SecItemUpdate((__bridge CFDictionaryRef) query, (__bridge CFDictionaryRef) update);
            if (status == errSecItemNotFound) {
                query[(__bridge id) kSecValueData] = value;
                query[(__bridge id) kSecAttrAccessible] = (__bridge id) kSecAttrAccessibleAfterFirstUnlock;
                status = SecItemAdd((__bridge CFDictionaryRef) query, nullptr);
            }
            return status == errSecSuccess;
        }
    }

    bool clearApiKey()
    {
        @autoreleasepool {
            NSMutableDictionary *query = baseQuery();
            const OSStatus status = SecItemDelete((__bridge CFDictionaryRef) query);
            return status == errSecSuccess || status == errSecItemNotFound;
        }
    }

}  // namespace stormclip
