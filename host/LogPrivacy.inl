// Removes private data from log text before it reaches a file or the clipboard.
// host\LogPrivacy.inl and content\shell\common\jade_log_privacy.h must stay
// identical, so that Jade.log and the Vega logs follow the same rules.
//
// Kept: times, process and thread ids, session GUIDs, status codes, hosts, page
// paths and the names of query parameters. Removed: every query value, fragments,
// everything after the host of a sign-in page except its plain words, tokens,
// passwords, authentication headers, e-mail addresses and Windows user names.
// Cleaning a text that is already clean changes nothing.
#pragma once
#include <cstddef>
#include <string>

namespace jade_log {

inline char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
inline bool Digit(char c) { return c >= '0' && c <= '9'; }
inline bool Letter(char c) { return Lower(c) >= 'a' && Lower(c) <= 'z'; }
inline bool Word(char c) { return Letter(c) || Digit(c); }
inline bool Hex(char c) { return Digit(c) || (Lower(c) >= 'a' && Lower(c) <= 'f'); }
inline bool TokenChar(char c) { return Word(c) || c == '-' || c == '_'; }
inline bool Slash(char c) { return c == '/' || c == '\\'; }

// Compares without case. |word| is in lower case.
inline bool At(const std::string& text, size_t at, const char* word) {
  for (; *word; ++word, ++at)
    if (at >= text.size() || Lower(text[at]) != *word) return false;
  return true;
}

template <size_t N>
bool IsOneOf(const std::string& value, const char* const (&list)[N]) {
  for (size_t i = 0; i < N; ++i)
    if (value == list[i]) return true;
  return false;
}

inline bool GuidAt(const std::string& text, size_t at) {
  if (at + 36 > text.size()) return false;
  for (size_t i = 0; i < 36; ++i) {
    const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
    if (dash ? text[at + i] != '-' : !Hex(text[at + i])) return false;
  }
  return true;
}

inline bool HasGuid(const std::string& text) {
  for (size_t i = 0; i + 36 <= text.size(); ++i)
    if (GuidAt(text, i)) return true;
  return false;
}

// Text that no person typed: an identifier, a signature or a key.
inline bool LooksLikeToken(const std::string& part) {
  size_t run = 0, longest = 0, digits = 0;
  bool hex = true;
  for (size_t i = 0; i < part.size(); ++i) {
    const char c = part[i];
    if (Digit(c)) ++digits;
    if (!Hex(c)) hex = false;
    run = Word(c) ? run + 1 : 0;
    if (run > longest) longest = run;
  }
  return HasGuid(part) || (hex && part.size() >= 16 && digits) || (longest >= 20 && digits) ||
         longest >= 40;
}

inline bool IsSignInHost(const std::string& host) {
  const char* const first[] = {"accounts", "account", "login", "signin", "auth", "oauth", "oauth2",
                               "sso", "idp", "id", "identity", "passport", "secure", "logon"};
  if (IsOneOf(host.substr(0, host.find('.')), first)) return true;
  const char* const parts[] = {"login.", "signin.", "oauth", "accounts.", ".okta.com", ".auth0.com"};
  for (const char* part : parts)
    if (host.find(part) != std::string::npos) return true;
  return false;
}

inline bool IsSignInPath(const std::string& segment) {
  const char* const words[] = {"oauth", "oauth2", "authorize", "auth", "login", "logon", "signin", "sign-in",
                               "sign_in", "servicelogin", "sso", "saml", "saml2", "token", "callback",
                               "reset", "resetpassword", "password", "verify", "verification", "confirm",
                               "magic-link", "magiclink", "invite", "activate"};
  std::string word;
  for (char c : segment) word += Lower(c);
  return IsOneOf(word, words);
}

// "/v3/signin/identifier" is useful in a report. "/reset/k3J9..." is a key.
inline bool PlainWord(const std::string& segment) {
  if (segment.size() > 24) return false;
  if (segment.size() <= 3) return true;
  // "oauth2" and "v2.0" are words too.
  size_t letters = 0;
  while (letters < segment.size() && (Letter(segment[letters]) || segment[letters] == '-' ||
         segment[letters] == '_' || segment[letters] == '.')) ++letters;
  for (size_t i = letters; i < segment.size(); ++i)
    if (i >= letters + 3 || (!Digit(segment[i]) && segment[i] != '.')) return false;
  return true;
}

// "a=1&b=2" becomes "a=*&b=*".
inline std::string CleanQuery(const std::string& query) {
  std::string clean;
  size_t at = 0;
  for (int count = 0; at <= query.size(); ++count) {
    size_t end = query.find_first_of("&;", at);
    if (end == std::string::npos) end = query.size();
    if (count) clean += '&';
    if (count == 16) return clean + "*";
    const std::string pair = query.substr(at, end - at);
    const size_t equals = pair.find('=');
    const std::string name = pair.substr(0, equals);
    if (equals == std::string::npos || name.size() > 32 || LooksLikeToken(name) ||
        name.find_first_of(":/%@") != std::string::npos)
      clean += pair.empty() ? "" : "*";
    else
      clean += name + (equals + 1 < pair.size() ? "=*" : "=");
    at = end + 1;
  }
  return clean;
}

// Cleans "scheme://rest". |rest| ends before the first blank or quote.
inline std::string CleanAddress(const std::string& scheme, const std::string& rest) {
  size_t end = rest.find_first_of("/?#\\");
  if (end == std::string::npos) end = rest.size();
  std::string host = rest.substr(0, end);
  const size_t user = host.rfind('@');
  if (user != std::string::npos) host = "*" + host.substr(user);
  std::string plain;
  for (char c : host) plain += Lower(c);
  bool sign_in = IsSignInHost(plain);

  size_t stop = rest.find_first_of("?#", end);
  if (stop == std::string::npos) stop = rest.size();
  const std::string path = rest.substr(end, stop - end);
  std::string clean = scheme + "://" + host;
  for (size_t at = 0; at < path.size();) {
    size_t next = path.find('/', at + 1);
    if (next == std::string::npos) next = path.size();
    std::string segment = path.substr(at + 1, next - at - 1);
    const size_t extra = segment.find(';');  // ";jsessionid=..."
    if (extra != std::string::npos) segment.erase(extra);
    clean += path[at];
    clean += segment != "*" && (LooksLikeToken(segment) || (sign_in && !PlainWord(segment))) ? "*" : segment;
    if (extra != std::string::npos) clean += ";*";
    sign_in = sign_in || IsSignInPath(segment);
    at = next;
  }
  if (stop < rest.size() && rest[stop] == '?') {
    size_t hash = rest.find('#', stop);
    if (hash == std::string::npos) hash = rest.size();
    if (hash > stop + 1) clean += sign_in ? "?*" : "?" + CleanQuery(rest.substr(stop + 1, hash - stop - 1));
    stop = hash;
  }
  if (stop < rest.size() && stop + 1 < rest.size()) clean += "#*";
  return clean;
}

// Finds the user name in "C:\Users\name\...", with any slashes. Returns its
// length, and in |name| where it starts.
inline size_t UserNameAt(const std::string& text, size_t at, size_t* name) {
  size_t start = at;
  while (start < text.size() && Slash(text[start])) ++start;
  if (start == at) return 0;
  if (At(text, start, "users")) start += 5;
  else if (At(text, start, "documents and settings")) start += 22;
  else if (At(text, start, "dokumente und einstellungen")) start += 27;  // German XP.
  else return 0;
  const size_t separator = start;
  while (start < text.size() && Slash(text[start])) ++start;
  if (start == separator || start >= text.size() || text[start] == '<') return 0;
  *name = start;
  // A name can contain blanks when the path goes on behind it.
  size_t end = start, blank = 0;
  while (end < text.size() && end - start < 64 && !Slash(text[end]) &&
         static_cast<unsigned char>(text[end]) >= 32 && std::string("\"<>|:*?=").find(text[end]) == std::string::npos) {
    if (text[end] == ' ' && !blank) blank = end;
    ++end;
  }
  if (blank && (end >= text.size() || !Slash(text[end]))) end = blank;
  std::string found;
  for (size_t i = start; i < end; ++i) found += Lower(text[i]);
  const char* const shared[] = {"", "public", "default", "default user", "all users"};
  return IsOneOf(found, shared) ? 0 : end - start;
}

// "Access-Token", "access_token" and "accessToken" are one name.
inline std::string FieldName(const std::string& text, size_t at, size_t* end) {
  std::string name;
  while (at < text.size() && (TokenChar(text[at]) || text[at] == '.') && name.size() < 40) {
    if (Word(text[at])) name += Lower(text[at]);
    ++at;
  }
  *end = at;
  return name;
}

inline bool IsSecretField(const std::string& name) {
  const char* const names[] = {
      "token", "accesstoken", "refreshtoken", "idtoken", "authtoken", "oauthtoken", "sessiontoken",
      "csrftoken", "xsrftoken", "csrf", "xsrf", "apikey", "key", "secret", "clientsecret", "password",
      "passwd", "pwd", "pass", "passphrase", "jsessionid", "phpsessid", "sessionid", "sid", "hsid", "ssid",
      "sapisid", "osid", "dsh", "tl", "oauthverifier", "codeverifier", "codechallenge", "authcode",
      "samlresponse", "samlrequest", "relaystate", "assertion", "credential", "credentials", "otp",
      "username", "email", "login", "loginhint"};
  return IsOneOf(name, names);
}

inline bool IsSecretHeader(const std::string& name) {
  const char* const names[] = {"authorization", "proxyauthorization", "cookie", "setcookie", "setcookie2",
                               "xauthtoken", "xcsrftoken", "xxsrftoken", "xapikey", "xaccesstoken"};
  return IsOneOf(name, names);
}

inline std::string Clean(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size();) {
    const char c = text[i];
    const bool boundary = !i || !Word(text[i - 1]);

    if (Slash(c)) {
      size_t name = 0;
      const size_t length = UserNameAt(text, i, &name);
      if (length) {
        out.append(text, i, name - i);
        out += "<user>";
        i = name + length;
        continue;
      }
    }
    // A query without an address in front of it, as pages print them.
    if ((c == '?' || c == '&') && i + 1 < text.size() && Word(text[i + 1])) {
      size_t end = 0;
      FieldName(text, i + 1, &end);
      if (end < text.size() && text[end] == '=') {
        size_t stop = end + 1;
        while (stop < text.size() && static_cast<unsigned char>(text[stop]) > 32 &&
               std::string("&\"'<>\\").find(text[stop]) == std::string::npos) ++stop;
        out.append(text, i, end + 1 - i);
        if (stop > end + 1) out += '*';
        i = stop;
        continue;
      }
    }
    if (!boundary || !Word(c)) {
      out += c;
      ++i;
      continue;
    }

    // The account number in a security identifier names one user.
    if (At(text, i, "s-1-5-21-")) {
      size_t end = i + 9;
      while (end < text.size() && (Digit(text[end]) || text[end] == '-' || text[end] == '*')) ++end;
      out += "S-1-5-21-*";
      i = end;
      continue;
    }

    // Addresses.
    if (Letter(c)) {
      size_t end = i;
      while (end < text.size() && end - i < 24 && (Word(text[end]) || text[end] == '+' || text[end] == '-' ||
             text[end] == '.')) ++end;
      if (end < text.size() && text[end] == ':') {
        const std::string scheme = text.substr(i, end - i);
        size_t stop = end + 1;
        while (stop < text.size() && static_cast<unsigned char>(text[stop]) > 32 && text[stop] != 127 &&
               std::string("\"<>`").find(text[stop]) == std::string::npos &&
               !(text[stop] == '\\' && !At(text, i, "file"))) ++stop;
        const std::string rest = text.substr(end + 1, stop - end - 1);
        std::string plain;
        for (char ch : scheme) plain += Lower(ch);
        if (rest.compare(0, 2, "//") == 0 && plain != "file") {
          out += CleanAddress(scheme, rest.substr(2));
          i = stop;
          continue;
        }
        const char* const opaque[] = {"mailto", "tel", "sms", "callto", "sip", "sips", "xmpp", "magnet",
                                      "javascript", "data"};
        if (!rest.empty() && IsOneOf(plain, opaque)) {
          out += scheme + ":*";
          i = stop;
          continue;
        }
      }
    }

    size_t end = 0;
    const std::string field = FieldName(text, i, &end);
    // The rest of an authentication header belongs to it.
    if (end < text.size() && IsSecretHeader(field)) {
      size_t value = end;
      while (value < text.size() && (text[value] == '"' || text[value] == '\'')) ++value;
      if (value < text.size() && (text[value] == ':' || text[value] == '=')) {
        size_t stop = value + 1;
        while (stop < text.size() && text[stop] != '\r' && text[stop] != '\n' &&
               !(text[stop] == '\\' && stop + 1 < text.size() && (text[stop + 1] == 'r' || text[stop + 1] == 'n'))) ++stop;
        out.append(text, i, value + 1 - i);
        if (stop > value + 1) out += " *";
        i = stop;
        continue;
      }
    }
    if ((field == "bearer" || field == "basic") && end < text.size() && text[end] == ' ') {
      size_t stop = end + 1;
      while (stop < text.size() && (TokenChar(text[stop]) || std::string("./+=~").find(text[stop]) != std::string::npos))
        ++stop;
      if (stop - end > 8) {
        out.append(text, i, end + 1 - i);
        out += '*';
        i = stop;
        continue;
      }
    }
    // token=..., "token":"..." and token: "..."
    if (end < text.size() && IsSecretField(field)) {
      size_t value = end;
      bool quoted = false;
      while (value < text.size() && (text[value] == '"' || text[value] == '\'' || text[value] == '\\')) {
        ++value;
        quoted = true;
      }
      const bool json = value < text.size() && text[value] == ':';
      if (value < text.size() && (text[value] == '=' || json)) {
        ++value;
        while (value < text.size() && text[value] == ' ') ++value;
        char quote = 0;
        size_t start = value;
        while (start < text.size() && (text[start] == '\\' || text[start] == '"' || text[start] == '\'')) {
          if (text[start] != '\\') quote = text[start];
          ++start;
          if (quote) break;
        }
        // "key: value" without quotes is ordinary writing.
        if (!json || quoted || quote) {
          size_t stop = start;
          while (stop < text.size() && text[stop] != '\r' && text[stop] != '\n' &&
                 (quote ? text[stop] != quote && text[stop] != '\\' :
                          std::string(" ,;&}\"'").find(text[stop]) == std::string::npos)) ++stop;
          out.append(text, i, start - i);
          if (stop > start) out += '*';
          i = stop;
          continue;
        }
      }
    }

    // E-mail addresses, web tokens and other long keys.
    size_t stop = i;
    while (stop < text.size() && (TokenChar(text[stop]) || std::string(".%+").find(text[stop]) != std::string::npos))
      ++stop;
    if (stop < text.size() && text[stop] == '@' && stop + 1 < text.size() && Word(text[stop + 1])) {
      size_t domain = stop + 1;
      while (domain < text.size() && (Word(text[domain]) || text[domain] == '-' || text[domain] == '.')) ++domain;
      const size_t dot = text.find('.', stop);
      if (dot != std::string::npos && dot + 1 < domain) {
        out += '*';
        out.append(text, stop, domain - stop);
        i = domain;
        continue;
      }
    }
    size_t token = i;
    while (token < text.size() && TokenChar(text[token])) ++token;
    const std::string word = text.substr(i, token - i);
    if (word.compare(0, 3, "eyJ") == 0 && word.size() >= 16) {
      while (token < text.size() && (TokenChar(text[token]) || text[token] == '.')) ++token;
      out += '*';
      i = token;
      continue;
    }
    if (word.size() >= 40 && !HasGuid(word)) {
      bool upper = false, lower = false, digit = false;
      for (char ch : word) {
        digit = digit || Digit(ch);
        lower = lower || (ch >= 'a' && ch <= 'z');
        upper = upper || (ch >= 'A' && ch <= 'Z');
      }
      if (upper && lower && digit) {
        out += '*';
        i = token;
        continue;
      }
    }
    // Take only the letters, so that the checks above see the next word.
    size_t next = i;
    while (next < text.size() && Word(text[next])) ++next;
    out.append(text, i, next - i);
    i = next;
  }
  return out;
}

}  // namespace jade_log
