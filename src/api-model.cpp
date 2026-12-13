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

#include "api-model.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <locale>
#include <map>
#include <sstream>
#include <utility>
#include <variant>

namespace stormclip {

namespace {

struct JsonValue;
using JsonObject = std::map<std::string, JsonValue>;
using JsonArray = std::vector<JsonValue>;

struct JsonValue {
	using Storage = std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject>;
	Storage value = nullptr;

	bool isNull() const { return std::holds_alternative<std::nullptr_t>(value); }
	bool isBool() const { return std::holds_alternative<bool>(value); }
	bool isNumber() const { return std::holds_alternative<double>(value); }
	bool isString() const { return std::holds_alternative<std::string>(value); }
	bool isArray() const { return std::holds_alternative<JsonArray>(value); }
	bool isObject() const { return std::holds_alternative<JsonObject>(value); }

	bool asBool(bool fallback = false) const { return isBool() ? std::get<bool>(value) : fallback; }
	double asDouble(double fallback = 0.0) const { return isNumber() ? std::get<double>(value) : fallback; }
	int64_t asInt64(int64_t fallback = 0) const
	{
		if (!isNumber())
			return fallback;
		const double d = std::get<double>(value);
		// Exact integer range of IEEE-754 double (2^53), safely within int64_t without domain error.
		constexpr double kMaxExactInt = 9007199254740992.0;
		if (!std::isfinite(d) || d < -kMaxExactInt || d > kMaxExactInt)
			return fallback;
		return static_cast<int64_t>(std::llround(d));
	}
	int asInt(int fallback = 0) const
	{
		if (!isNumber())
			return fallback;
		const double d = std::get<double>(value);
		if (!std::isfinite(d) || d < static_cast<double>(std::numeric_limits<int>::min()) ||
		    d > static_cast<double>(std::numeric_limits<int>::max()))
			return fallback;
		return static_cast<int>(std::llround(d));
	}
	std::string asString(const std::string &fallback = {}) const
	{
		return isString() ? std::get<std::string>(value) : fallback;
	}
	const JsonArray *asArray() const { return isArray() ? &std::get<JsonArray>(value) : nullptr; }
	const JsonObject *asObject() const { return isObject() ? &std::get<JsonObject>(value) : nullptr; }

	const JsonValue *field(const std::string &key) const
	{
		const auto *obj = asObject();
		if (!obj)
			return nullptr;
		const auto it = obj->find(key);
		return it == obj->end() ? nullptr : &it->second;
	}
};

constexpr int kMaxJsonDepth = 32;

class JsonParser {
public:
	explicit JsonParser(const std::string &input) : src_(input) {}

	std::optional<JsonValue> parse()
	{
		skipWs();
		auto val = parseValue(0);
		if (!val)
			return std::nullopt;
		skipWs();
		if (pos_ != src_.size())
			return std::nullopt;
		return val;
	}

private:
	void skipWs()
	{
		while (pos_ < src_.size() &&
		       (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' || src_[pos_] == '\n'))
			++pos_;
	}

	bool consume(const char *lit)
	{
		size_t i = 0;
		while (lit[i] != '\0') {
			if (pos_ + i >= src_.size() || src_[pos_ + i] != lit[i])
				return false;
			++i;
		}
		pos_ += i;
		return true;
	}

	static void appendUtf8(std::string &out, uint32_t cp)
	{
		if (cp <= 0x7F) {
			out.push_back(static_cast<char>(cp));
		} else if (cp <= 0x7FF) {
			out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		} else if (cp <= 0xFFFF) {
			out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		} else if (cp <= 0x10FFFF) {
			out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		}
	}

	bool parseHex4(uint32_t &out)
	{
		if (pos_ + 4 > src_.size())
			return false;
		uint32_t v = 0;
		for (int i = 0; i < 4; ++i) {
			const unsigned char c = static_cast<unsigned char>(src_[pos_++]);
			v <<= 4;
			if (c >= '0' && c <= '9')
				v |= static_cast<uint32_t>(c - '0');
			else if (c >= 'a' && c <= 'f')
				v |= static_cast<uint32_t>(10 + c - 'a');
			else if (c >= 'A' && c <= 'F')
				v |= static_cast<uint32_t>(10 + c - 'A');
			else
				return false;
		}
		out = v;
		return true;
	}

	std::optional<std::string> parseString()
	{
		if (pos_ >= src_.size() || src_[pos_] != '"')
			return std::nullopt;
		++pos_;
		std::string out;
		while (pos_ < src_.size()) {
			const char c = src_[pos_++];
			if (c == '"')
				return out;
			if (static_cast<unsigned char>(c) < 0x20)
				return std::nullopt;
			if (c != '\\') {
				out.push_back(c);
				continue;
			}
			if (pos_ >= src_.size())
				return std::nullopt;
			const char esc = src_[pos_++];
			switch (esc) {
			case '"':
			case '\\':
			case '/':
				out.push_back(esc);
				break;
			case 'b':
				out.push_back('\b');
				break;
			case 'f':
				out.push_back('\f');
				break;
			case 'n':
				out.push_back('\n');
				break;
			case 'r':
				out.push_back('\r');
				break;
			case 't':
				out.push_back('\t');
				break;
			case 'u': {
				uint32_t cp = 0;
				if (!parseHex4(cp))
					return std::nullopt;
				if (cp >= 0xD800 && cp <= 0xDBFF) {
					if (pos_ + 2 > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1] != 'u')
						return std::nullopt;
					pos_ += 2;
					uint32_t low = 0;
					if (!parseHex4(low) || low < 0xDC00 || low > 0xDFFF)
						return std::nullopt;
					cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
				} else if (cp >= 0xDC00 && cp <= 0xDFFF) {
					return std::nullopt;
				}
				appendUtf8(out, cp);
				break;
			}
			default:
				return std::nullopt;
			}
		}
		return std::nullopt;
	}

	std::optional<JsonValue> parseNumber()
	{
		const size_t start = pos_;
		if (pos_ < src_.size() && src_[pos_] == '-')
			++pos_;
		if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_])))
			return std::nullopt;
		if (src_[pos_] == '0') {
			++pos_;
		} else {
			while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_])))
				++pos_;
		}
		if (pos_ < src_.size() && src_[pos_] == '.') {
			++pos_;
			if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_])))
				return std::nullopt;
			while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_])))
				++pos_;
		}
		if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
			++pos_;
			if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-'))
				++pos_;
			if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_])))
				return std::nullopt;
			while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_])))
				++pos_;
		}
		const std::string token = src_.substr(start, pos_ - start);
		std::istringstream iss(token);
		iss.imbue(std::locale::classic());
		double num = 0.0;
		iss >> num;
		if (iss.fail() || !iss.eof() || !std::isfinite(num))
			return std::nullopt;
		return JsonValue{num};
	}

	std::optional<JsonValue> parseArray(int depth)
	{
		++pos_; // '['
		JsonArray arr;
		skipWs();
		if (pos_ < src_.size() && src_[pos_] == ']') {
			++pos_;
			return JsonValue{std::move(arr)};
		}
		while (pos_ < src_.size()) {
			auto elem = parseValue(depth + 1);
			if (!elem)
				return std::nullopt;
			arr.push_back(std::move(*elem));
			skipWs();
			if (pos_ < src_.size() && src_[pos_] == ',') {
				++pos_;
				skipWs();
				continue;
			}
			if (pos_ < src_.size() && src_[pos_] == ']') {
				++pos_;
				return JsonValue{std::move(arr)};
			}
			return std::nullopt;
		}
		return std::nullopt;
	}

	std::optional<JsonValue> parseObject(int depth)
	{
		++pos_; // '{'
		JsonObject obj;
		skipWs();
		if (pos_ < src_.size() && src_[pos_] == '}') {
			++pos_;
			return JsonValue{std::move(obj)};
		}
		while (pos_ < src_.size()) {
			auto key = parseString();
			if (!key)
				return std::nullopt;
			skipWs();
			if (pos_ >= src_.size() || src_[pos_] != ':')
				return std::nullopt;
			++pos_;
			skipWs();
			auto val = parseValue(depth + 1);
			if (!val)
				return std::nullopt;
			obj.insert_or_assign(std::move(*key), std::move(*val));
			skipWs();
			if (pos_ < src_.size() && src_[pos_] == ',') {
				++pos_;
				skipWs();
				continue;
			}
			if (pos_ < src_.size() && src_[pos_] == '}') {
				++pos_;
				return JsonValue{std::move(obj)};
			}
			return std::nullopt;
		}
		return std::nullopt;
	}

	std::optional<JsonValue> parseValue(int depth)
	{
		if (depth > kMaxJsonDepth || pos_ >= src_.size())
			return std::nullopt;
		skipWs();
		if (pos_ >= src_.size())
			return std::nullopt;
		switch (src_[pos_]) {
		case '{':
			return parseObject(depth);
		case '[':
			return parseArray(depth);
		case '"': {
			auto s = parseString();
			if (!s)
				return std::nullopt;
			return JsonValue{std::move(*s)};
		}
		case 't':
			return consume("true") ? std::optional<JsonValue>(JsonValue{true}) : std::nullopt;
		case 'f':
			return consume("false") ? std::optional<JsonValue>(JsonValue{false}) : std::nullopt;
		case 'n':
			return consume("null") ? std::optional<JsonValue>(JsonValue{nullptr}) : std::nullopt;
		default:
			if (src_[pos_] == '-' || std::isdigit(static_cast<unsigned char>(src_[pos_])))
				return parseNumber();
			return std::nullopt;
		}
	}

	const std::string &src_;
	size_t pos_ = 0;
};

std::string jsonEscape(const std::string &raw)
{
	std::string out;
	out.reserve(raw.size() + 2);
	out.push_back('"');
	for (unsigned char c : raw) {
		switch (c) {
		case '"':
			out += "\\\"";
			break;
		case '\\':
			out += "\\\\";
			break;
		case '\b':
			out += "\\b";
			break;
		case '\f':
			out += "\\f";
			break;
		case '\n':
			out += "\\n";
			break;
		case '\r':
			out += "\\r";
			break;
		case '\t':
			out += "\\t";
			break;
		default:
			if (c < 0x20) {
				char buf[7];
				const char *hex = "0123456789abcdef";
				buf[0] = '\\';
				buf[1] = 'u';
				buf[2] = '0';
				buf[3] = '0';
				buf[4] = hex[(c >> 4) & 0xF];
				buf[5] = hex[c & 0xF];
				buf[6] = '\0';
				out += buf;
			} else {
				out.push_back(static_cast<char>(c));
			}
			break;
		}
	}
	out.push_back('"');
	return out;
}

std::string trim(const std::string &s)
{
	size_t start = 0;
	while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start])))
		++start;
	size_t end = s.size();
	while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1])))
		--end;
	return s.substr(start, end - start);
}

RestreamView readRestreamObject(const JsonValue &root)
{
	RestreamView view;
	// Said for an account without Restream too, so it is read before the rest is left out.
	if (const auto *account = root.field("account"); account && account->isObject()) {
		if (const auto *name = account->field("name"))
			view.accountName = trim(name->asString());
	}
	if (const auto *locked = root.field("locked"); locked && locked->asBool()) {
		view.locked = true;
		return view;
	}
	if (const auto *server = root.field("server"))
		view.server = server->asString();
	if (const auto *servers = root.field("servers"); servers && servers->asArray()) {
		for (const auto &entry : *servers->asArray()) {
			const auto *name = entry.field("name");
			const auto *url = entry.field("url");
			if (name && url && !name->asString().empty() && isValidRtmpUrl(url->asString()))
				view.servers.push_back({name->asString(), url->asString()});
		}
	}
	if (view.servers.empty() && isValidRtmpUrl(view.server))
		view.servers.push_back({"StormClip", view.server});

	if (const auto *key = root.field("key"); key && key->isObject()) {
		if (const auto *id = key->field("id"))
			view.keyId = id->asString();
	}
	if (const auto *relay = root.field("relay"))
		view.relay = relay->asBool();
	if (const auto *live = root.field("live"))
		view.live = live->asBool();
	if (const auto *since = root.field("since"))
		view.sinceMs = since->asInt64();
	if (const auto *video = root.field("video"))
		view.video = video->asString();
	if (const auto *kbps = root.field("kbps"))
		view.kbps = kbps->asInt();
	if (const auto *err = root.field("error"))
		view.error = err->asString();
	if (const auto *title = root.field("title"); title && title->isString()) {
		view.hasTitle = true;
		view.title = title->asString();
	}

	if (const auto *targets = root.field("targets"); targets && targets->asArray()) {
		for (const auto &item : *targets->asArray()) {
			if (!item.isObject())
				continue;
			RestreamTarget t;
			if (const auto *f = item.field("platform"))
				t.platform = f->asString();
			if (const auto *f = item.field("name"))
				t.name = f->asString();
			if (const auto *f = item.field("saved"))
				t.saved = f->asBool();
			if (const auto *f = item.field("on"))
				t.on = f->asBool();
			if (const auto *f = item.field("status"))
				t.status = f->asString();
			if (const auto *f = item.field("error"))
				t.error = f->asString();
			if (const auto *ch = item.field("channel"); ch && ch->isObject()) {
				if (const auto *n = ch->field("name"))
					t.channelName = n->asString();
			}
			if (const auto *info = item.field("info"); info && info->isObject()) {
				t.info.hasInfo = true;
				if (const auto *f = info->field("title"))
					t.info.ownTitle = trim(f->asString());
				if (const auto *f = info->field("connectable"))
					t.info.connectable = f->asBool();
				if (const auto *acc = info->field("account"); acc && acc->isObject())
					t.info.connected = true;
				if (const auto *lnk = info->field("linked"); lnk && lnk->isObject())
					t.info.linkedForClips = true;
				if (const auto *sent = info->field("sent"); sent && sent->isObject()) {
					t.info.sent = true;
					if (const auto *at = sent->field("at"))
						t.info.sentAtMs = at->asInt64();
					if (const auto *err = sent->field("error"))
						t.info.sentError = trim(err->asString());
				}
			}
			if (!t.platform.empty())
				view.targets.push_back(std::move(t));
		}
	}
	return view;
}

bool isTokenChar(unsigned char c)
{
	return std::isalnum(c) || c == '_' || c == '-' || c == '.';
}

bool startsWithLabel(const std::string &text, const std::string &label)
{
	if (label.empty() || text.size() < label.size())
		return false;
	for (size_t i = 0; i < label.size(); ++i) {
		if (std::tolower(static_cast<unsigned char>(text[i])) !=
		    std::tolower(static_cast<unsigned char>(label[i])))
			return false;
	}
	if (text.size() == label.size())
		return true;
	return !std::isalnum(static_cast<unsigned char>(text[label.size()]));
}

std::string joinList(const std::vector<std::string> &items)
{
	if (items.empty())
		return {};
	if (items.size() == 1)
		return items[0];
	if (items.size() == 2)
		return items[0] + " and " + items[1];
	std::string out;
	for (size_t i = 0; i < items.size(); ++i) {
		if (i > 0)
			out += (i + 1 == items.size()) ? " and " : ", ";
		out += items[i];
	}
	return out;
}

std::string formatTargetError(const std::string &label, const std::string &rawError)
{
	std::string msg = trim(rawError);
	if (!startsWithLabel(msg, label))
		msg = label + ": " + msg;
	if (!msg.empty() && msg.back() != '.' && msg.back() != '!' && msg.back() != '?')
		msg.push_back('.');
	return msg;
}

std::string joinParts(const std::vector<std::string> &parts)
{
	std::string out;
	for (size_t i = 0; i < parts.size(); ++i) {
		if (i > 0)
			out.push_back(' ');
		out += parts[i];
	}
	return out;
}

} // namespace

std::optional<RestreamView> parseRestreamView(const std::string &json)
{
	auto parsed = JsonParser(json).parse();
	if (!parsed || !parsed->isObject())
		return std::nullopt;
	return readRestreamObject(*parsed);
}

std::optional<RestreamKeyResult> parseRestreamKeyResult(const std::string &json)
{
	auto parsed = JsonParser(json).parse();
	if (!parsed || !parsed->isObject())
		return std::nullopt;
	const auto *sk = parsed->field("streamKey");
	if (!sk || !sk->isString() || sk->asString().empty())
		return std::nullopt;
	RestreamKeyResult result;
	result.view = readRestreamObject(*parsed);
	result.streamKey = sk->asString();
	return result;
}

std::optional<std::vector<LiveRecording>> parseLiveRecordings(const std::string &json)
{
	auto parsed = JsonParser(json).parse();
	if (!parsed || !parsed->isObject())
		return std::nullopt;
	const auto *recs = parsed->field("recordings");
	if (!recs || !recs->asArray())
		return std::nullopt;
	std::vector<LiveRecording> out;
	for (const auto &item : *recs->asArray()) {
		if (!item.isObject())
			continue;
		LiveRecording r;
		if (const auto *f = item.field("id"))
			r.id = f->asString();
		if (const auto *f = item.field("channel"))
			r.channel = f->asString();
		if (const auto *f = item.field("platform"))
			r.platform = f->asString();
		if (const auto *f = item.field("status"))
			r.status = f->asString();
		if (const auto *f = item.field("waiting"))
			r.waiting = f->asBool();
		if (const auto *f = item.field("recordedSec"))
			r.recordedSec = f->asInt();
		if (const auto *f = item.field("restream"); f && f->isObject())
			r.isRestream = true;
		if (!r.id.empty())
			out.push_back(std::move(r));
	}
	return out;
}

std::optional<ClipResult> parseClipResult(const std::string &json)
{
	auto parsed = JsonParser(json).parse();
	if (!parsed || !parsed->isObject())
		return std::nullopt;
	const auto *jobId = parsed->field("jobId");
	if (!jobId || !jobId->isString() || jobId->asString().empty())
		return std::nullopt;
	return ClipResult{jobId->asString()};
}

std::optional<SignInStart> parseSignInStart(const std::string &json)
{
	auto parsed = JsonParser(json).parse();
	if (!parsed || !parsed->isObject())
		return std::nullopt;
	const auto *id = parsed->field("id");
	const auto *code = parsed->field("code");
	const auto *expires = parsed->field("expiresIn");
	if (!id || !id->isString() || !code || !code->isString() || !expires || !expires->isNumber())
		return std::nullopt;
	SignInStart out{id->asString(), code->asString(), 0};
	if (out.id.empty() || out.id.size() > 100 || out.code.size() < 4 || out.code.size() > 12)
		return std::nullopt;
	for (unsigned char c : out.code) {
		if (!std::isdigit(c) && !(c >= 'A' && c <= 'Z') && c != '-')
			return std::nullopt;
	}
	out.expiresInSec = std::min(expires->asInt(), 3600);
	if (out.expiresInSec < 1)
		return std::nullopt;
	return out;
}

std::optional<SignInWait> parseSignInWait(const std::string &json)
{
	auto parsed = JsonParser(json).parse();
	if (!parsed || !parsed->isObject())
		return std::nullopt;
	const auto *status = parsed->field("status");
	if (!status || !status->isString())
		return std::nullopt;
	const std::string said = status->asString();
	if (said == "waiting")
		return SignInWait{SignInStatus::Waiting, {}};
	if (said == "denied")
		return SignInWait{SignInStatus::Denied, {}};
	if (said == "expired")
		return SignInWait{SignInStatus::Expired, {}};
	if (said != "approved")
		return std::nullopt;
	const auto *keyId = parsed->field("keyId");
	if (!keyId || !keyId->isString())
		return std::nullopt;
	const std::string id = keyId->asString();
	const bool shaped = id.size() == 12 && std::all_of(id.begin(), id.end(), [](unsigned char c) {
				    return std::isalnum(c) || c == '-' || c == '_';
			    });
	if (!shaped)
		return std::nullopt;
	return SignInWait{SignInStatus::Approved, id};
}

std::string parseErrorMessage(const std::string &json)
{
	auto parsed = JsonParser(json).parse();
	if (!parsed || !parsed->isObject())
		return {};
	const auto *err = parsed->field("error");
	return (err && err->isString()) ? err->asString() : std::string{};
}

std::string buildTitleBody(const std::string &title)
{
	return "{\"title\":" + jsonEscape(title) + "}";
}

std::string buildClipBody(int minutes)
{
	const int clamped = std::max(1, std::min(minutes, 60));
	return "{\"minutes\":" + std::to_string(clamped) + "}";
}

std::string buildSignInBody(const std::string &client, const std::string &keyHash)
{
	return "{\"client\":" + jsonEscape(client) + ",\"keyHash\":" + jsonEscape(keyHash) + "}";
}

std::string buildSignInIdBody(const std::string &id)
{
	return "{\"id\":" + jsonEscape(id) + "}";
}

bool isValidIpv4Literal(const std::string &ip)
{
	int octets = 0;
	size_t i = 0;
	while (i < ip.size()) {
		if (octets == 4)
			return false;
		const size_t start = i;
		int val = 0;
		while (i < ip.size() && std::isdigit(static_cast<unsigned char>(ip[i]))) {
			val = val * 10 + (ip[i] - '0');
			if (val > 255)
				return false;
			++i;
		}
		const size_t len = i - start;
		if (len == 0 || len > 3 || (len > 1 && ip[start] == '0'))
			return false;
		++octets;
		if (i < ip.size()) {
			if (ip[i] != '.')
				return false;
			++i;
			if (i == ip.size())
				return false;
		}
	}
	return octets == 4;
}

bool isValidIpv6Literal(const std::string &ip)
{
	if (ip.size() < 2 || ip.size() > 45 || ip.find(':') == std::string::npos)
		return false;
	bool seenCompress = false;
	int groups = 0;
	size_t i = 0;
	while (i < ip.size()) {
		if (ip[i] == ':') {
			if (i + 1 >= ip.size() || ip[i + 1] != ':' || seenCompress)
				return false;
			seenCompress = true;
			i += 2;
			if (i == ip.size())
				break;
			continue;
		}
		if (ip.find(':', i) == std::string::npos && ip.find('.', i) != std::string::npos) {
			if (!isValidIpv4Literal(ip.substr(i)))
				return false;
			groups += 2;
			i = ip.size();
			break;
		}
		const size_t start = i;
		while (i < ip.size() && std::isxdigit(static_cast<unsigned char>(ip[i])))
			++i;
		const size_t len = i - start;
		if (len == 0 || len > 4)
			return false;
		++groups;
		if (i < ip.size()) {
			if (ip[i] != ':')
				return false;
			if (i + 1 < ip.size() && ip[i + 1] == ':')
				continue;
			++i;
			if (i == ip.size())
				return false;
		}
	}
	return seenCompress ? (groups <= 7) : (groups == 8);
}

bool isValidHostname(const std::string &host)
{
	if (host.empty() || host.size() > 253 || host.front() == '.' || host.back() == '.')
		return false;
	size_t labelStart = 0;
	while (labelStart < host.size()) {
		const size_t dot = host.find('.', labelStart);
		const size_t labelEnd = dot == std::string::npos ? host.size() : dot;
		const size_t len = labelEnd - labelStart;
		if (len == 0 || len > 63 || host[labelStart] == '-' || host[labelEnd - 1] == '-')
			return false;
		for (size_t i = labelStart; i < labelEnd; ++i) {
			const unsigned char c = static_cast<unsigned char>(host[i]);
			if (!std::isalnum(c) && c != '-')
				return false;
		}
		if (dot == std::string::npos)
			break;
		labelStart = dot + 1;
	}
	return true;
}

bool parseAuthorityHost(const std::string &authority, std::string &outHost)
{
	if (authority.empty() || authority.find('@') != std::string::npos)
		return false;

	std::string host;
	std::string portStr;
	bool bracketed = false;
	if (authority.front() == '[') {
		bracketed = true;
		const size_t close = authority.find(']');
		if (close == std::string::npos || close <= 1)
			return false;
		host = authority.substr(1, close - 1);
		if (close + 1 < authority.size()) {
			if (authority[close + 1] != ':')
				return false;
			portStr = authority.substr(close + 2);
			if (portStr.empty())
				return false;
		}
	} else {
		const size_t colon = authority.find(':');
		if (colon == std::string::npos) {
			host = authority;
		} else {
			if (authority.find(':', colon + 1) != std::string::npos)
				return false;
			host = authority.substr(0, colon);
			portStr = authority.substr(colon + 1);
			if (portStr.empty())
				return false;
		}
	}
	if (bracketed ? !isValidIpv6Literal(host) : !isValidHostname(host))
		return false;
	if (!portStr.empty()) {
		if (portStr.size() > 5)
			return false;
		int port = 0;
		for (unsigned char c : portStr) {
			if (!std::isdigit(c))
				return false;
			port = port * 10 + (c - '0');
		}
		if (port < 1 || port > 65535)
			return false;
	}
	for (char &c : host)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	outHost = std::move(host);
	return true;
}

bool isAllowedApiUrl(const std::string &url)
{
	if (url.empty())
		return false;
	for (unsigned char c : url) {
		if (std::isspace(c) || c < 0x20)
			return false;
	}
	const size_t schemePos = url.find("://");
	if (schemePos == std::string::npos)
		return false;
	std::string scheme = url.substr(0, schemePos);
	for (char &c : scheme)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

	const size_t authStart = schemePos + 3;
	const size_t pathStart = url.find_first_of("/?#", authStart);
	const std::string authority = pathStart == std::string::npos ? url.substr(authStart)
								     : url.substr(authStart, pathStart - authStart);
	std::string host;
	if (!parseAuthorityHost(authority, host))
		return false;

	if (scheme == "https")
		return true;
	if (scheme == "http")
		return host == "localhost" || host == "127.0.0.1" || host == "::1";
	return false;
}

bool isValidRtmpUrl(const std::string &url)
{
	if (url.empty())
		return false;
	std::string lower = url;
	for (char &c : lower)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	size_t schemeEnd = 0;
	if (lower.rfind("rtmp://", 0) == 0)
		schemeEnd = 7;
	else if (lower.rfind("rtmps://", 0) == 0)
		schemeEnd = 8;
	else
		return false;

	for (unsigned char c : url) {
		if (std::isspace(c) || c < 0x20 || c == '"' || c == '\'' || c == '\\')
			return false;
	}
	const size_t delim = url.find_first_of("/?#", schemeEnd);
	if (delim == std::string::npos || delim == schemeEnd || url[delim] != '/')
		return false;
	const std::string authority = url.substr(schemeEnd, delim - schemeEnd);
	std::string host;
	if (!parseAuthorityHost(authority, host))
		return false;
	const size_t pathEnd = url.find_first_of("?#", delim + 1);
	const size_t pathLen = (pathEnd == std::string::npos ? url.size() : pathEnd) - (delim + 1);
	return pathLen > 0;
}

std::string normalizeRtmpUrl(const std::string &url)
{
	std::string s = trim(url);
	const size_t schemePos = s.find("://");
	if (schemePos == std::string::npos)
		return s;
	const size_t hostStart = schemePos + 3;
	const size_t authorityEnd = s.find_first_of("/?#", hostStart);
	const size_t lowerEnd = authorityEnd == std::string::npos ? s.size() : authorityEnd;
	for (size_t i = 0; i < lowerEnd; ++i)
		s[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
	if (authorityEnd != std::string::npos && s[authorityEnd] == '/') {
		const size_t suffixPos = s.find_first_of("?#", authorityEnd);
		const size_t pathEnd = suffixPos == std::string::npos ? s.size() : suffixPos;
		size_t trimmedPathEnd = pathEnd;
		while (trimmedPathEnd > authorityEnd + 1 && s[trimmedPathEnd - 1] == '/')
			--trimmedPathEnd;
		if (trimmedPathEnd < pathEnd)
			s.erase(trimmedPathEnd, pathEnd - trimmedPathEnd);
	}
	return s;
}

std::string extractRestreamKeyId(const std::string &streamKey)
{
	if (streamKey.rfind("rs_", 0) != 0)
		return {};
	for (unsigned char c : streamKey) {
		if (std::isspace(c) || c < 0x20)
			return {};
	}
	const size_t q = streamKey.find("?pass=");
	if (q == std::string::npos || q <= 3 || q + 6 >= streamKey.size())
		return {};
	return streamKey.substr(0, q);
}

std::string matchingServerName(const std::string &obsServerUrl, const RestreamView &view)
{
	const std::string norm = normalizeRtmpUrl(obsServerUrl);
	if (norm.empty())
		return {};
	for (const auto &choice : view.servers) {
		if (normalizeRtmpUrl(choice.url) == norm)
			return choice.name;
	}
	if (!view.server.empty() && normalizeRtmpUrl(view.server) == norm)
		return "StormClip";
	return {};
}

bool matchesRestreamService(const std::string &serviceType, const std::string &obsServerUrl,
			    const std::string &obsKeyId, const RestreamView &view)
{
	if (serviceType != "rtmp_custom")
		return false;
	if (view.keyId.empty() || obsKeyId.empty() || obsKeyId != view.keyId)
		return false;
	return !matchingServerName(obsServerUrl, view).empty();
}

StreamRoute streamRoute(const std::string &obsKeyId, bool obsHasKey, const RestreamView &view)
{
	if (view.locked)
		return StreamRoute::Unknown;
	if (!obsKeyId.empty())
		return obsKeyId == view.keyId ? StreamRoute::Restream : StreamRoute::OtherKey;
	return obsHasKey ? StreamRoute::Elsewhere : StreamRoute::NotSet;
}

std::string summarizeTitleSync(const RestreamView &view)
{
	if (view.locked)
		return {};

	if (trim(view.title).empty()) {
		std::vector<std::string> parts = {"Stream title cleared."};
		for (const auto &target : view.targets) {
			if (!target.info.hasInfo || target.info.sentError.empty())
				continue;
			const std::string label = target.name.empty() ? target.platform : target.name;
			parts.push_back(formatTargetError(label, target.info.sentError));
		}
		return joinParts(parts);
	}

	bool anyInfo = false;
	for (const auto &target : view.targets) {
		if (target.info.hasInfo) {
			anyInfo = true;
			break;
		}
	}
	if (!anyInfo)
		return "Saved in StormClip.";

	std::vector<std::string> updated;
	std::vector<std::string> failed;
	std::vector<std::string> pending;
	std::vector<std::string> ownTitle;
	std::vector<std::string> needsConnect;
	std::vector<std::string> manual;

	for (const auto &target : view.targets) {
		if (!target.info.hasInfo)
			continue;
		const std::string label = target.name.empty() ? target.platform : target.name;
		if (!target.info.ownTitle.empty()) {
			ownTitle.push_back(label);
		} else if (!target.info.sentError.empty()) {
			failed.push_back(formatTargetError(label, target.info.sentError));
		} else if (target.info.connected && target.info.sent) {
			updated.push_back(label);
		} else if (target.info.connected) {
			pending.push_back(label);
		} else if (target.info.linkedForClips || target.info.connectable) {
			needsConnect.push_back(label);
		} else {
			manual.push_back(label);
		}
	}

	std::vector<std::string> parts;
	if (!updated.empty())
		parts.push_back("Updated " + joinList(updated) + ".");
	else if (failed.empty())
		parts.push_back("Saved in StormClip only.");

	for (const auto &msg : failed)
		parts.push_back(msg);

	if (!pending.empty())
		parts.push_back("Not sent to " + joinList(pending) + " yet.");
	if (!ownTitle.empty())
		parts.push_back(joinList(ownTitle) +
				(ownTitle.size() == 1 ? " keeps its own title." : " keep their own titles."));
	if (!needsConnect.empty())
		parts.push_back("Connect " + joinList(needsConnect) + " in StormClip Dashboard to sync titles.");
	if (!manual.empty())
		parts.push_back(joinList(manual) + " must be set manually.");

	return joinParts(parts);
}

std::optional<LiveRecording> pickActiveRecording(const std::vector<LiveRecording> &recordings)
{
	auto isActive = [](const LiveRecording &r) {
		return !r.waiting && (r.status == "recording" || r.status == "starting");
	};
	for (const auto &r : recordings) {
		if (isActive(r) && r.isRestream)
			return r;
	}
	for (const auto &r : recordings) {
		if (isActive(r))
			return r;
	}
	return std::nullopt;
}

bool isPlausibleApiKey(const std::string &key)
{
	if (key.size() < 12 || key.size() > 256 || key.rfind("sck_", 0) != 0)
		return false;
	const size_t dot = key.find('.', 4);
	if (dot == std::string::npos || dot == 4 || dot + 1 >= key.size())
		return false;
	for (unsigned char c : key) {
		if (!isTokenChar(c))
			return false;
	}
	return true;
}

std::string extractApiKeyPrefix(const std::string &key)
{
	if (!isPlausibleApiKey(key))
		return {};
	const size_t dot = key.find('.', 4);
	return dot == std::string::npos ? std::string() : key.substr(0, dot);
}

std::string redactSecrets(const std::string &text)
{
	std::string out = text;
	size_t pos = 0;
	while ((pos = out.find("sck_", pos)) != std::string::npos) {
		size_t end = pos + 4;
		while (end < out.size() && isTokenChar(static_cast<unsigned char>(out[end])))
			++end;
		out.replace(pos, end - pos, "sck_[redacted]");
		pos += 14;
	}
	pos = 0;
	while ((pos = out.find("?pass=", pos)) != std::string::npos) {
		size_t end = pos + 6;
		while (end < out.size() && !std::isspace(static_cast<unsigned char>(out[end])) && out[end] != '"' &&
		       out[end] != '\'' && out[end] != '&')
			++end;
		out.replace(pos, end - pos, "?pass=[redacted]");
		pos += 16;
	}
	return out;
}

} // namespace stormclip
