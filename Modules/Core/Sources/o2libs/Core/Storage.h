#pragma once

#include "o2/Utils/Singleton.h"
#include "o2/Utils/Types/Containers/Map.h"
#include "o2/Utils/Types/Containers/Vector.h"
#include "o2/Utils/Types/Ref.h"
#include "o2/Utils/Types/String.h"

using namespace o2;

// Persistent storage access macros
#define o2Storage o2libs::Storage::Instance()

namespace o2libs
{
    // ----------------------------------------------------------------------------------------
    // Storage backend interface. Keeps string values by short ascii keys like "rc.manifest"
    // ----------------------------------------------------------------------------------------
    class IStorageBackend: public RefCounterable
    {
    public:
        // Reads the value by key. Returns false when there is no such key
        virtual bool Read(const String& key, String& value) const = 0;

        // Writes the value by key
        virtual void Write(const String& key, const String& value) = 0;

        // Removes the key
        virtual void Remove(const String& key) = 0;

        // Returns the keys that start with the prefix
        virtual Vector<String> GetKeys(const String& prefix) const = 0;
    };

    // ------------------------------------------------------------------
    // Storage backend in memory. Used in tests and where nothing persists
    // ------------------------------------------------------------------
    class MemoryStorageBackend: public IStorageBackend
    {
    public:
        // Default constructor
        explicit MemoryStorageBackend(RefCounter* refCounter);

        // Reads the value by key. Returns false when there is no such key
        bool Read(const String& key, String& value) const override;

        // Writes the value by key
        void Write(const String& key, const String& value) override;

        // Removes the key
        void Remove(const String& key) override;

        // Returns the keys that start with the prefix
        Vector<String> GetKeys(const String& prefix) const override;

    protected:
        Map<String, String> mValues; // Stored values
    };

    // ------------------------------------------------------------------------------------
    // Storage backend in a folder: one file per key, written through a temporary file, so
    // that an interrupted write leaves the previous value
    // ------------------------------------------------------------------------------------
    class FileStorageBackend: public IStorageBackend
    {
    public:
        // Constructor with the folder to keep the values in
        FileStorageBackend(RefCounter* refCounter, const String& folder);

        // Reads the value by key. Returns false when there is no such key
        bool Read(const String& key, String& value) const override;

        // Writes the value by key
        void Write(const String& key, const String& value) override;

        // Removes the key
        void Remove(const String& key) override;

        // Returns the keys that start with the prefix
        Vector<String> GetKeys(const String& prefix) const override;

        // Returns the folder the values are kept in
        const String& GetFolder() const;

    protected:
        String mFolder; // Folder with value files

    protected:
        // Returns the file path of the key
        String GetKeyPath(const String& key) const;
    };

    // ---------------------------------------------------------------------------------------------
    // Cookies of a page: the whole cookie string to read, one cookie at a time to write. In the browser
    // it is document.cookie; tests give their own
    // ---------------------------------------------------------------------------------------------
    class ICookieJar: public RefCounterable
    {
    public:
        // Returns all cookies visible to the page as "name=value; name2=value2"
        virtual String GetCookies() const = 0;

        // Sets one cookie for maxAgeSeconds; zero removes it
        virtual void SetCookie(const String& name, const String& value, int maxAgeSeconds) = 0;
    };

    // ---------------------------------------------------------------------------------------------
    // Storage backend in cookies, with another backend under it. Keys with one of the cookie prefixes
    // (the player's identity and save) are written to cookies and mirrored to the other backend; the
    // rest (caches of remote configs) and values too large for cookies go to the other backend only:
    // cookies travel with every request to the site, and servers refuse requests with a header of
    // more than ~8 KB. A value is split into cookies of chunkSize bytes. When the page cannot keep
    // cookies (blocked, a third-party frame) everything stays in the other backend
    // ---------------------------------------------------------------------------------------------
    class CookieStorageBackend: public IStorageBackend
    {
    public:
        String         prefix = "o2s.";                   // Prefix of the cookie names
        Vector<String> cookieKeys = { "core.", "save." }; // Prefixes of the keys kept in cookies
        int            chunkSize = 3000;                  // Bytes of an encoded value in one cookie
        int            maxValueSize = 6000;               // Largest encoded value kept in cookies
        int            maxAge = 400*24*60*60;             // Lifetime of the cookies, seconds; browsers cap it at 400 days

    public:
        // Constructor with the cookies and the backend under them; the latter may be null
        CookieStorageBackend(RefCounter* refCounter, const Ref<ICookieJar>& cookies, const Ref<IStorageBackend>& fallback);

        // Reads the value by key: from cookies, else from the other backend
        bool Read(const String& key, String& value) const override;

        // Writes the value by key
        void Write(const String& key, const String& value) override;

        // Removes the key from cookies and from the other backend
        void Remove(const String& key) override;

        // Returns the keys that start with the prefix, of cookies and of the other backend
        Vector<String> GetKeys(const String& prefix) const override;

        // Returns true when the key is kept in cookies
        bool IsCookieKey(const String& key) const;

        // Returns true when the page keeps cookies; false after a written cookie did not come back
        bool AreCookiesAvailable() const;

        // Encodes a value for a cookie: JSON quotes and commas become ' and |, the rest a cookie cannot hold becomes %XX
        static String EncodeValue(const String& value);

        // Decodes a value encoded by EncodeValue
        static String DecodeValue(const String& value);

    protected:
        Ref<ICookieJar>      mCookies;                 // Cookies of the page
        Ref<IStorageBackend> mFallback;                // Backend for what is not in cookies; may be null
        bool                 mCookiesAvailable = true; // Did written cookies come back so far

    protected:
        // Returns the cookies of the page by name
        Map<String, String> ParseCookies() const;

        // Returns the cookie name of the key; chunks are "<name>.<index>"
        String GetCookieName(const String& key) const;

        // Reads the value from cookies. Returns false when it is not there or not whole
        bool ReadCookie(const Map<String, String>& cookies, const String& key, String& value) const;

        // Writes the value to cookies. Returns false when it does not fit or the page keeps no cookies
        bool WriteCookie(const String& key, const String& value);

        // Removes the cookies of the key
        void RemoveCookie(const Map<String, String>& cookies, const String& key);
    };

#if defined(PLATFORM_WASM)
    // ---------------------------------------------------------------
    // Cookies of the page the game runs on: document.cookie, path "/"
    // ---------------------------------------------------------------
    class BrowserCookieJar: public ICookieJar
    {
    public:
        // Default constructor
        explicit BrowserCookieJar(RefCounter* refCounter);

        // Returns all cookies visible to the page as "name=value; name2=value2"
        String GetCookies() const override;

        // Sets one cookie for maxAgeSeconds; zero removes it
        void SetCookie(const String& name, const String& value, int maxAgeSeconds) override;
    };

    // ---------------------------------------------------------------------------------------
    // Storage backend in the browser's localStorage: the only thing in a web build that stays
    // after the page is reloaded
    // ---------------------------------------------------------------------------------------
    class LocalStorageBackend: public IStorageBackend
    {
    public:
        // Constructor with the prefix of the keys in localStorage
        LocalStorageBackend(RefCounter* refCounter, const String& prefix);

        // Reads the value by key. Returns false when there is no such key
        bool Read(const String& key, String& value) const override;

        // Writes the value by key
        void Write(const String& key, const String& value) override;

        // Removes the key
        void Remove(const String& key) override;

        // Returns the keys that start with the prefix
        Vector<String> GetKeys(const String& prefix) const override;

    protected:
        String mPrefix; // Prefix of the keys in localStorage
    };
#endif

    // -------------------------------------------------------------------------------------------
    // Persistent key-value storage of the o2libs modules. Keeps values in the writable folder of
    // the application on every platform; in the browser the player's identity and save are kept
    // in cookies (mirrored to localStorage) and the rest in localStorage
    // -------------------------------------------------------------------------------------------
    class Storage: public Singleton<Storage>
    {
    public:
        // Default constructor. The platform backend is created on first use
        explicit Storage(RefCounter* refCounter);

        // Destructor
        ~Storage();

        // Returns the value by key, or the default one when there is no such key
        String Get(const String& key, const String& defaultValue = "") const;

        // Stores the value by key
        void Set(const String& key, const String& value);

        // Returns true when the key is stored
        bool Has(const String& key) const;

        // Removes the key
        void Remove(const String& key);

        // Returns the stored keys that start with the prefix
        Vector<String> GetKeys(const String& prefix) const;

        // Replaces the backend. Null restores the platform one
        void SetBackend(const Ref<IStorageBackend>& backend);

        // Returns the backend; creates the platform one on first use
        const Ref<IStorageBackend>& GetBackend() const;

        // Sets the application name: a part of the platform folder path. Call before first use
        void SetApplicationName(const String& name);

        // Returns the writable folder of the application on this platform, empty when there is none
        String GetWritableFolder() const;

    protected:
        mutable Ref<IStorageBackend> mBackend; // Current backend

        String mApplicationName = "Default"; // Application name in the platform folder path
    };
}
