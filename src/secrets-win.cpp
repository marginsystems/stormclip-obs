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

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincred.h>

namespace stormclip {

namespace {

constexpr wchar_t kTargetName[] = L"StormClipOBS/api-key";
constexpr wchar_t kUserName[] = L"stormclip";

} // namespace

std::string loadApiKey()
{
	PCREDENTIALW cred = nullptr;
	if (!CredReadW(kTargetName, CRED_TYPE_GENERIC, 0, &cred) || !cred)
		return {};
	std::string result;
	if (cred->CredentialBlob && cred->CredentialBlobSize > 0) {
		result.assign(reinterpret_cast<const char *>(cred->CredentialBlob), cred->CredentialBlobSize);
	}
	CredFree(cred);
	return result;
}

bool saveApiKey(const std::string &apiKey)
{
	if (apiKey.empty())
		return clearApiKey();
	if (apiKey.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE)
		return false;

	CREDENTIALW cred{};
	cred.Type = CRED_TYPE_GENERIC;
	cred.TargetName = const_cast<LPWSTR>(kTargetName);
	cred.UserName = const_cast<LPWSTR>(kUserName);
	cred.CredentialBlobSize = static_cast<DWORD>(apiKey.size());
	cred.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char *>(apiKey.data()));
	cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
	return CredWriteW(&cred, 0) != FALSE;
}

bool clearApiKey()
{
	if (CredDeleteW(kTargetName, CRED_TYPE_GENERIC, 0) != FALSE)
		return true;
	return GetLastError() == ERROR_NOT_FOUND;
}

} // namespace stormclip
