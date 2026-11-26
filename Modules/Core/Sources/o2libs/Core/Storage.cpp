#include "o2/stdafx.h"
#include "Storage.h"

#include "o2/Utils/FileSystem/FileSystem.h"

#include <algorithm>
#include <cstdlib>

#if defined(PLATFORM_WASM)
#include <emscripten.h>
#endif

#if defined(PLATFORM_ANDROID)
#include "o2/Application/Application.h"
#endif

namespace o2
{
    DECLARE_SINGLETON(o2libs::Storage);
}

namespace o2libs
{
    MemoryStorageBackend::MemoryStorageBackend(RefCounter* refCounter)
    {
        SetRefCounter(refCounter);
    }

    bool MemoryStorageBackend::Read(const String& key, String& value) const
    {
        return mValues.TryGetValue(key, value);
    }

    void MemoryStorageBackend::Write(const String& key, const String& value)
    {
        mValues[key] = value;
    }

    void MemoryStorageBackend::Remove(const String& key)
    {
        mValues.Remove(key);
    }

    Vector<String> MemoryStorageBackend::GetKeys(const String& prefix) const
    {
        Vector<String> res;
        for (auto& kv : mValues)
        {
            if (kv.first.StartsWith(prefix))
                res.Add(kv.first);
        }

        return res;
    }

    namespace
    {
        const char* hexDigits = "0123456789ABCDEF";

        bool IsPlainChar(char c)
        {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                c == '.' || c == '_' || c == '-';
        }

        // Keys become file names: anything outside [A-Za-z0-9._-] is written as %XX
        String EscapeKey(const String& key)
        {
            std::string res;
            for (char c : key)
            {
                if (IsPlainChar(c))
                    res += c;
                else
                {
                    res += '%';
                    res += hexDigits[((unsigned char)c) >> 4];
                    res += hexDigits[((unsigned char)c) & 15];
                }
            }

            return String(res.c_str());
        }

        int HexValue(char c)
        {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return -1;
        }

        String UnescapeKey(const String& name)
        {
            std::string res;
            int length = name.Length();
            for (int i = 0; i < length; i++)
            {
                if (name[i] == '%' && i + 2 < length && HexValue(name[i + 1]) >= 0 && HexValue(name[i + 2]) >= 0)
                {
                    res += (char)(HexValue(name[i + 1])*16 + HexValue(name[i + 2]));
                    i += 2;
                }
                else
                    res += name[i];
            }

            return String(res.c_str());
        }

        const char* valueExtension = ".val";
    }

    FileStorageBackend::FileStorageBackend(RefCounter* refCounter, const String& folder):
        mFolder(folder)
    {
        SetRefCounter(refCounter);
    }

    String FileStorageBackend::GetKeyPath(const String& key) const
    {
        return mFolder + "/" + EscapeKey(key) + valueExtension;
    }

    bool FileStorageBackend::Read(const String& key, String& value) const
    {
        String path = GetKeyPath(key);
        if (!o2FileSystem.IsFileExist(path))
            return false;

        value = FileSystem::ReadFile(path);
        return true;
    }

    void FileStorageBackend::Write(const String& key, const String& value)
    {
        if (!o2FileSystem.IsFolderExist(mFolder))
            o2FileSystem.FolderCreate(mFolder);

        // Through a temporary file: a crash in the middle leaves the previous value
        String path = GetKeyPath(key);
        String temp = path + ".tmp";
        FileSystem::WriteFile(temp, value);

        if (o2FileSystem.IsFileExist(path))
            o2FileSystem.FileDelete(path);

        o2FileSystem.FileMove(temp, path);
    }

    void FileStorageBackend::Remove(const String& key)
    {
        String path = GetKeyPath(key);
        if (o2FileSystem.IsFileExist(path))
            o2FileSystem.FileDelete(path);
    }

    Vector<String> FileStorageBackend::GetKeys(const String& prefix) const
    {
        Vector<String> res;
        if (!o2FileSystem.IsFolderExist(mFolder))
            return res;

        for (auto& file : o2FileSystem.GetFolderInfo(mFolder).files)
        {
            String name = FileSystem::GetPathWithoutDirectories(file.path);
            if (!name.EndsWith(valueExtension))
                continue;

            String key = UnescapeKey(name.SubStr(0, name.Length() - (int)strlen(valueExtension)));
            if (key.StartsWith(prefix))
                res.Add(key);
        }

        return res;
    }

    const String& FileStorageBackend::GetFolder() const
    {
        return mFolder;
    }

    namespace
    {
        // What a cookie value may hold as it is (RFC 6265 cookie-octet), except the escape '%' and the stand-ins of
        // the JSON quote and comma, which a cookie cannot hold: '\'' and '|'
        bool IsCookieOctet(unsigned char c)
        {
            return c == 0x21 || (c >= 0x23 && c <= 0x2B && c != 0x25 && c != 0x27) || (c >= 0x2D && c <= 0x3A) ||
                (c >= 0x3C && c <= 0x5B) || (c >= 0x5D && c <= 0x7E && c != 0x7C);
        }

        const char* chunkCountMark = "n";
    }

    CookieStorageBackend::CookieStorageBackend(RefCounter* refCounter, const Ref<ICookieJar>& cookies,
                                               const Ref<IStorageBackend>& fallback):
        mCookies(cookies), mFallback(fallback)
    {
        SetRefCounter(refCounter);
    }

    String CookieStorageBackend::EncodeValue(const String& value)
    {
        std::string res;
        res.reserve(value.length() + value.length()/4);
        for (char c : value)
        {
            if (c == '"')
                res += '\'';
            else if (c == ',')
                res += '|';
            else if (IsCookieOctet((unsigned char)c))
                res += c;
            else
            {
                res += '%';
                res += hexDigits[((unsigned char)c) >> 4];
                res += hexDigits[((unsigned char)c) & 15];
            }
        }

        return String(res.c_str());
    }

    String CookieStorageBackend::DecodeValue(const String& value)
    {
        std::string res;
        int length = value.Length();
        for (int i = 0; i < length; i++)
        {
            char c = value[i];
            if (c == '%' && i + 2 < length && HexValue(value[i + 1]) >= 0 && HexValue(value[i + 2]) >= 0)
            {
                res += (char)(HexValue(value[i + 1])*16 + HexValue(value[i + 2]));
                i += 2;
            }
            else if (c == '\'')
                res += '"';
            else if (c == '|')
                res += ',';
            else
                res += c;
        }

        return String(res.c_str());
    }

    bool CookieStorageBackend::IsCookieKey(const String& key) const
    {
        for (auto& keyPrefix : cookieKeys)
        {
            if (key.StartsWith(keyPrefix))
                return true;
        }

        return false;
    }

    bool CookieStorageBackend::AreCookiesAvailable() const
    {
        return mCookiesAvailable;
    }

    Map<String, String> CookieStorageBackend::ParseCookies() const
    {
        Map<String, String> res;
        if (!mCookies)
            return res;

        for (auto& pair : mCookies->GetCookies().Split(";"))
        {
            int separator = pair.Find('=');
            if (separator <= 0)
                continue;

            String name = pair.SubStr(0, separator).Trimed(" ");
            if (name.StartsWith(prefix))
                res[name] = pair.SubStr(separator + 1).Trimed(" ");
        }

        return res;
    }

    String CookieStorageBackend::GetCookieName(const String& key) const
    {
        return prefix + EscapeKey(key);
    }

    bool CookieStorageBackend::ReadCookie(const Map<String, String>& cookies, const String& key, String& value) const
    {
        String name = GetCookieName(key);

        String countText;
        if (!cookies.TryGetValue(name + "." + chunkCountMark, countText))
            return false;

        int count = atoi(countText.Data());
        if (count <= 0 || count > 64)
            return false;

        std::string encoded;
        for (int i = 0; i < count; i++)
        {
            String chunk;
            if (!cookies.TryGetValue(name + "." + String(i), chunk))
                return false;

            encoded += chunk.Data();
        }

        value = DecodeValue(String(encoded.c_str()));
        return true;
    }

    bool CookieStorageBackend::WriteCookie(const String& key, const String& value)
    {
        if (!mCookies)
            return false;

        auto cookies = ParseCookies();
        if (!mCookiesAvailable)
        {
            RemoveCookie(cookies, key);
            return false;
        }

        String encoded = EncodeValue(value);
        if (encoded.Length() > maxValueSize)
        {
            RemoveCookie(cookies, key);
            return false;
        }

        String name = GetCookieName(key);
        int count = std::max(1, (encoded.Length() + chunkSize - 1)/chunkSize);

        // The count goes last: a page closed in the middle leaves a value that does not read, not a mixed one
        mCookies->SetCookie(name + "." + chunkCountMark, "0", 0);
        for (int i = 0; i < count; i++)
            mCookies->SetCookie(name + "." + String(i), encoded.SubStr(i*chunkSize, std::min((i + 1)*chunkSize, encoded.Length())), maxAge);

        for (int i = count; cookies.ContainsKey(name + "." + String(i)); i++)
            mCookies->SetCookie(name + "." + String(i), "", 0);

        mCookies->SetCookie(name + "." + chunkCountMark, String(count), maxAge);

        String check;
        if (!ReadCookie(ParseCookies(), key, check) || check != value)
        {
            mCookiesAvailable = false;
            RemoveCookie(ParseCookies(), key);
            return false;
        }

        return true;
    }

    void CookieStorageBackend::RemoveCookie(const Map<String, String>& cookies, const String& key)
    {
        if (!mCookies)
            return;

        String name = GetCookieName(key);
        for (auto& kv : cookies)
        {
            if (kv.first.StartsWith(name + "."))
                mCookies->SetCookie(kv.first, "", 0);
        }
    }

    bool CookieStorageBackend::Read(const String& key, String& value) const
    {
        if (IsCookieKey(key) && ReadCookie(ParseCookies(), key, value))
            return true;

        return mFallback && mFallback->Read(key, value);
    }

    void CookieStorageBackend::Write(const String& key, const String& value)
    {
        if (IsCookieKey(key))
            WriteCookie(key, value);

        if (mFallback)
            mFallback->Write(key, value);
    }

    void CookieStorageBackend::Remove(const String& key)
    {
        if (IsCookieKey(key))
            RemoveCookie(ParseCookies(), key);

        if (mFallback)
            mFallback->Remove(key);
    }

    Vector<String> CookieStorageBackend::GetKeys(const String& keyPrefix) const
    {
        Vector<String> res;
        if (mFallback)
            res = mFallback->GetKeys(keyPrefix);

        String mark = String(".") + chunkCountMark;
        for (auto& kv : ParseCookies())
        {
            if (!kv.first.EndsWith(mark))
                continue;

            String key = UnescapeKey(kv.first.SubStr(prefix.Length(), kv.first.Length() - mark.Length()));
            if (key.StartsWith(keyPrefix) && !res.Contains(key))
                res.Add(key);
        }

        return res;
    }

#if defined(PLATFORM_WASM)
    EM_JS(char*, o2libs_cookies_get, (), {
        try { return stringToNewUTF8(document.cookie || ""); } catch (e) { return stringToNewUTF8(""); }
    });

    // SameSite=None needs https; such a cookie is also kept where the game is framed by another site and the browser allows it
    EM_JS(void, o2libs_cookie_set, (const char* name, const char* value, int maxAge), {
        try {
            var secure = location.protocol === "https:";
            document.cookie = UTF8ToString(name) + "=" + UTF8ToString(value) + "; path=/; max-age=" + maxAge +
                (secure ? "; SameSite=None; Secure" : "; SameSite=Lax");
        } catch (e) {}
    });

    BrowserCookieJar::BrowserCookieJar(RefCounter* refCounter)
    {
        SetRefCounter(refCounter);
    }

    String BrowserCookieJar::GetCookies() const
    {
        char* data = o2libs_cookies_get();
        String res(data);
        free(data);
        return res;
    }

    void BrowserCookieJar::SetCookie(const String& name, const String& value, int maxAgeSeconds)
    {
        o2libs_cookie_set(name.Data(), value.Data(), maxAgeSeconds);
    }

    // Returns a malloc'ed string or 0. localStorage throws in private windows, hence the try blocks
    EM_JS(char*, o2libs_storage_get, (const char* key), {
        try {
            var v = localStorage.getItem(UTF8ToString(key));
            if (v === null) return 0;
            return stringToNewUTF8(v);
        } catch (e) { return 0; }
    });

    EM_JS(void, o2libs_storage_set, (const char* key, const char* value), {
        try { localStorage.setItem(UTF8ToString(key), UTF8ToString(value)); } catch (e) {}
    });

    EM_JS(void, o2libs_storage_remove, (const char* key), {
        try { localStorage.removeItem(UTF8ToString(key)); } catch (e) {}
    });

    // Keys starting with the prefix, joined with '\n'
    EM_JS(char*, o2libs_storage_keys, (const char* prefix), {
        var res = [];
        try {
            var p = UTF8ToString(prefix);
            for (var i = 0; i < localStorage.length; i++) {
                var k = localStorage.key(i);
                if (k !== null && k.indexOf(p) === 0) res.push(k);
            }
        } catch (e) {}
        return stringToNewUTF8(res.join('\n'));
    });

    LocalStorageBackend::LocalStorageBackend(RefCounter* refCounter, const String& prefix):
        mPrefix(prefix)
    {
        SetRefCounter(refCounter);
    }

    bool LocalStorageBackend::Read(const String& key, String& value) const
    {
        char* data = o2libs_storage_get((mPrefix + key).Data());
        if (!data)
            return false;

        value = String(data);
        free(data);
        return true;
    }

    void LocalStorageBackend::Write(const String& key, const String& value)
    {
        o2libs_storage_set((mPrefix + key).Data(), value.Data());
    }

    void LocalStorageBackend::Remove(const String& key)
    {
        o2libs_storage_remove((mPrefix + key).Data());
    }

    Vector<String> LocalStorageBackend::GetKeys(const String& prefix) const
    {
        Vector<String> res;

        char* data = o2libs_storage_keys((mPrefix + prefix).Data());
        if (!data)
            return res;

        String joined(data);
        free(data);

        if (joined.IsEmpty())
            return res;

        for (auto& key : joined.Split("\n"))
            res.Add(key.SubStr(mPrefix.Length()));

        return res;
    }
#endif

    Storage::Storage(RefCounter* refCounter):
        Singleton<Storage>(refCounter)
    {}

    Storage::~Storage()
    {
        if (mInstance == this)
            mInstance = nullptr;
    }

    String Storage::Get(const String& key, const String& defaultValue /*= ""*/) const
    {
        String value;
        return GetBackend()->Read(key, value) ? value : defaultValue;
    }

    void Storage::Set(const String& key, const String& value)
    {
        GetBackend()->Write(key, value);
    }

    bool Storage::Has(const String& key) const
    {
        String value;
        return GetBackend()->Read(key, value);
    }

    void Storage::Remove(const String& key)
    {
        GetBackend()->Remove(key);
    }

    Vector<String> Storage::GetKeys(const String& prefix) const
    {
        return GetBackend()->GetKeys(prefix);
    }

    void Storage::SetBackend(const Ref<IStorageBackend>& backend)
    {
        mBackend = backend;
    }

    const Ref<IStorageBackend>& Storage::GetBackend() const
    {
        if (!mBackend)
        {
#if defined(PLATFORM_WASM)
            mBackend = mmake<CookieStorageBackend>(mmake<BrowserCookieJar>(), mmake<LocalStorageBackend>("o2libs/"));
#else
            String folder = GetWritableFolder();
            if (folder.IsEmpty())
                mBackend = mmake<MemoryStorageBackend>();
            else
                mBackend = mmake<FileStorageBackend>(folder);
#endif
        }

        return mBackend;
    }

    void Storage::SetApplicationName(const String& name)
    {
        mApplicationName = name;
    }

    String Storage::GetWritableFolder() const
    {
        auto env = [](const char* name) { const char* value = std::getenv(name); return String(value ? value : ""); };

        String base;

#if defined(PLATFORM_WASM)
        return String();
#elif defined(PLATFORM_ANDROID)
        base = o2Application.GetDataPath();
#elif defined(PLATFORM_WINDOWS)
        base = env("APPDATA");
#elif defined(PLATFORM_MAC) || defined(PLATFORM_IOS)
        base = env("HOME");
        if (!base.IsEmpty())
            base += "/Library/Application Support";
#else
        base = env("XDG_DATA_HOME");
        if (base.IsEmpty() && !env("HOME").IsEmpty())
            base = env("HOME") + "/.local/share";
#endif

        if (base.IsEmpty())
            return String();

        return base + "/o2libs/" + mApplicationName;
    }
}
