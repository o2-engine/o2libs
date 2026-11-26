#include "o2/stdafx.h"
#include "o2/Utils/FileSystem/FileSystem.h"
#include "o2libs/Core/PlayerIdentity.h"
#include "o2libs/Core/Storage.h"
#include <gtest/gtest.h>

using namespace o2;
using namespace o2libs;

namespace
{
    String TempFolder(const char* name)
    {
        String folder = String("o2libs-test-") + name;
        if (o2FileSystem.IsFolderExist(folder))
            o2FileSystem.FolderRemove(folder);

        return folder;
    }

    struct BackendGuard
    {
        BackendGuard(const Ref<IStorageBackend>& backend) { o2Storage.SetBackend(backend); o2PlayerIdentity.Reset(); }
        ~BackendGuard() { o2Storage.SetBackend(nullptr); o2PlayerIdentity.Reset(); }
    };
}

TEST(Storage, MemoryBackendKeepsValues)
{
    BackendGuard guard(mmake<MemoryStorageBackend>());

    EXPECT_FALSE(o2Storage.Has("a"));
    EXPECT_EQ(o2Storage.Get("a", "fallback"), String("fallback"));

    o2Storage.Set("a", "1");
    o2Storage.Set("b.x", "2");
    o2Storage.Set("b.y", "3");

    EXPECT_TRUE(o2Storage.Has("a"));
    EXPECT_EQ(o2Storage.Get("a"), String("1"));
    EXPECT_EQ(o2Storage.GetKeys("b.").Count(), 2);

    o2Storage.Remove("b.x");
    EXPECT_EQ(o2Storage.GetKeys("b.").Count(), 1);
    EXPECT_FALSE(o2Storage.Has("b.x"));
}

TEST(Storage, FileBackendSurvivesReopen)
{
    String folder = TempFolder("reopen");

    {
        auto backend = mmake<FileStorageBackend>(folder);
        backend->Write("rc.manifest", "{\"a\":1}");
        backend->Write("rc.manifest", "{\"a\":2}");
    }

    auto backend = mmake<FileStorageBackend>(folder);
    String value;
    EXPECT_TRUE(backend->Read("rc.manifest", value));
    EXPECT_EQ(value, String("{\"a\":2}"));
    EXPECT_FALSE(backend->Read("missing", value));

    o2FileSystem.FolderRemove(folder);
}

TEST(Storage, FileBackendEscapesKeys)
{
    String folder = TempFolder("escape");
    auto backend = mmake<FileStorageBackend>(folder);

    String odd = "rc.o2c_key/../x:y";
    backend->Write(odd, "v");
    backend->Write("rc.plain", "w");

    String value;
    EXPECT_TRUE(backend->Read(odd, value));
    EXPECT_EQ(value, String("v"));

    auto keys = backend->GetKeys("rc.");
    EXPECT_EQ(keys.Count(), 2);
    EXPECT_TRUE(keys.Contains(odd));

    // Nothing escaped the folder
    EXPECT_EQ(o2FileSystem.GetFolderInfo(folder).files.Count(), 2);
    EXPECT_EQ(o2FileSystem.GetFolderInfo(folder).folders.Count(), 0);

    backend->Remove(odd);
    EXPECT_FALSE(backend->Read(odd, value));

    o2FileSystem.FolderRemove(folder);
}

TEST(PlayerIdentity, IsCreatedOnceAndKept)
{
    auto backend = mmake<MemoryStorageBackend>();
    BackendGuard guard(backend);

    String id = o2PlayerIdentity.GetId();
    EXPECT_FALSE(id.IsEmpty());
    EXPECT_TRUE(o2PlayerIdentity.IsNew());
    EXPECT_EQ(o2PlayerIdentity.GetId(), id);

    // The next run
    o2PlayerIdentity.Reset();
    EXPECT_EQ(o2PlayerIdentity.GetId(), id);
    EXPECT_FALSE(o2PlayerIdentity.IsNew());
}

TEST(PlayerIdentity, GameAccountReplacesIt)
{
    BackendGuard guard(mmake<MemoryStorageBackend>());

    o2PlayerIdentity.GetId();
    o2PlayerIdentity.SetId("account-42");

    o2PlayerIdentity.Reset();
    EXPECT_EQ(o2PlayerIdentity.GetId(), String("account-42"));
}

TEST(PlayerIdentity, TwoInstallsDiffer)
{
    String first, second;
    {
        BackendGuard guard(mmake<MemoryStorageBackend>());
        first = o2PlayerIdentity.GetId();
    }
    {
        BackendGuard guard(mmake<MemoryStorageBackend>());
        second = o2PlayerIdentity.GetId();
    }

    EXPECT_NE(first, second);
}

namespace
{
    // document.cookie as browsers keep it: max-age 0 removes, a cookie over 4096 bytes is dropped, off - nothing is kept
    class FakeCookieJar: public ICookieJar
    {
    public:
        Map<String, String> cookies;
        bool                enabled = true;
        int                 writes = 0;

    public:
        FakeCookieJar(RefCounter* refCounter) { SetRefCounter(refCounter); }

        String GetCookies() const override
        {
            String res;
            for (auto& kv : cookies)
                res += (res.IsEmpty() ? "" : "; ") + kv.first + "=" + kv.second;

            return res;
        }

        void SetCookie(const String& name, const String& value, int maxAgeSeconds) override
        {
            writes++;
            if (!enabled || name.Length() + value.Length() > 4096)
                return;

            if (maxAgeSeconds <= 0)
                cookies.Remove(name);
            else
                cookies[name] = value;
        }

        int SizeOf(const String& prefix) const
        {
            int size = 0;
            for (auto& kv : cookies)
            {
                if (kv.first.StartsWith(prefix))
                    size += kv.first.Length() + kv.second.Length() + 3;
            }

            return size;
        }
    };

    String LongJson(int length)
    {
        String res = "{\"s\":\"";
        for (int i = 0; res.Length() < length; i++)
            res += String::Format("%c, \"%i\"; ", 'a' + i%26, i);

        return res + "\"}";
    }
}

TEST(CookieStorage, KeepsTheSaveInCookiesAndMirrorsIt)
{
    auto jar = mmake<FakeCookieJar>();
    auto mirror = mmake<MemoryStorageBackend>();
    auto backend = mmake<CookieStorageBackend>(jar, mirror);

    String save = "{\"player\":\"p-1\",\"sections\":{\"wordfall\":{\"v\":1,\"data\":{\"coins\":1200,\"name\":\"Ёж; ok, \\\"q\\\" 100%\"}}}}";
    backend->Write("save.o2c_key", save);
    backend->Write("core.playerId", "p-1");

    EXPECT_GT(jar->SizeOf("o2s.save.o2c_key."), 0);
    String value;
    ASSERT_TRUE(backend->Read("save.o2c_key", value));
    EXPECT_EQ(value, save);
    EXPECT_TRUE(mirror->Read("save.o2c_key", value));
    EXPECT_EQ(value, save);

    // cookies alone bring the save back: the mirror was cleared
    auto reopened = mmake<CookieStorageBackend>(jar, mmake<MemoryStorageBackend>());
    ASSERT_TRUE(reopened->Read("save.o2c_key", value));
    EXPECT_EQ(value, save);
    ASSERT_TRUE(reopened->Read("core.playerId", value));
    EXPECT_EQ(value, String("p-1"));

    auto keys = reopened->GetKeys("save.");
    EXPECT_EQ(keys.Count(), 1);
    EXPECT_TRUE(keys.Contains(String("save.o2c_key")));

    // no cookie value carries what a cookie cannot hold
    for (auto& kv : jar->cookies)
    {
        for (char c : kv.second)
            EXPECT_TRUE(c != ';' && c != ',' && c != ' ' && c != '"' && c != '\\' && (unsigned char)c < 0x7F) << kv.first.Data();
    }
}

TEST(CookieStorage, CompactJsonStaysCompactInACookie)
{
    String save = "{\"sections\":{\"wordfall\":{\"v\":1,\"data\":{\"bestScores\":[1200,1350,980,2210,1875],\"stars\":[3,2,1,3,3],"
                  "\"seenTutorials\":[\"basics\",\"boosters\"],\"name\":\"it's a | pipe\"}}}}";
    String encoded = CookieStorageBackend::EncodeValue(save);
    EXPECT_LE(encoded.Length(), save.Length() + 12) << encoded.Data();
    EXPECT_EQ(CookieStorageBackend::DecodeValue(encoded), save);
}

TEST(CookieStorage, SplitsALargeValueIntoChunks)
{
    auto jar = mmake<FakeCookieJar>();
    auto backend = mmake<CookieStorageBackend>(jar, mmake<MemoryStorageBackend>());
    backend->chunkSize = 1000;

    String large = LongJson(2500);
    backend->Write("save.k", large);
    EXPECT_TRUE(jar->cookies.ContainsKey("o2s.save.k.2"));

    auto reopened = mmake<CookieStorageBackend>(jar, nullptr);
    String value;
    ASSERT_TRUE(reopened->Read("save.k", value));
    EXPECT_EQ(value, large);

    // a smaller value leaves no chunks of the larger one behind
    backend->Write("save.k", "{\"small\":1}");
    EXPECT_FALSE(jar->cookies.ContainsKey("o2s.save.k.1"));
    EXPECT_FALSE(jar->cookies.ContainsKey("o2s.save.k.2"));
    ASSERT_TRUE(reopened->Read("save.k", value));
    EXPECT_EQ(value, String("{\"small\":1}"));
}

TEST(CookieStorage, AValueWithAChunkMissingDoesNotRead)
{
    auto jar = mmake<FakeCookieJar>();
    auto backend = mmake<CookieStorageBackend>(jar, nullptr);
    backend->chunkSize = 500;

    backend->Write("save.k", LongJson(1200));
    jar->cookies.Remove("o2s.save.k.1");

    String value;
    EXPECT_FALSE(backend->Read("save.k", value));
}

TEST(CookieStorage, CachesAndTooLargeValuesStayOutOfCookies)
{
    auto jar = mmake<FakeCookieJar>();
    auto mirror = mmake<MemoryStorageBackend>();
    auto backend = mmake<CookieStorageBackend>(jar, mirror);

    backend->Write("rc.o2c_key.manifest", "{\"a\":1}");
    EXPECT_EQ(jar->SizeOf("o2s."), 0) << "remote config caches live in localStorage only";

    backend->Write("save.k", "{\"small\":1}");
    EXPECT_GT(jar->SizeOf("o2s.save.k."), 0);

    String large = LongJson(backend->maxValueSize + 100);
    backend->Write("save.k", large);
    EXPECT_EQ(jar->SizeOf("o2s.save.k."), 0) << "a save over the cookie budget leaves cookies, the old copy too";

    String value;
    ASSERT_TRUE(backend->Read("save.k", value));
    EXPECT_EQ(value, large);
    ASSERT_TRUE(backend->Read("rc.o2c_key.manifest", value));
    EXPECT_EQ(value, String("{\"a\":1}"));
}

TEST(CookieStorage, APageWithoutCookiesKeepsEverythingInTheMirror)
{
    auto jar = mmake<FakeCookieJar>();
    jar->enabled = false;
    auto backend = mmake<CookieStorageBackend>(jar, mmake<MemoryStorageBackend>());

    backend->Write("save.k", "{\"a\":1}");
    EXPECT_FALSE(backend->AreCookiesAvailable());

    int writes = jar->writes;
    backend->Write("save.k", "{\"a\":2}");
    EXPECT_EQ(jar->writes, writes) << "no more cookie writes once they did not come back";

    String value;
    ASSERT_TRUE(backend->Read("save.k", value));
    EXPECT_EQ(value, String("{\"a\":2}"));
}

TEST(CookieStorage, ReadsWhatLocalStorageKeptBeforeCookies)
{
    auto jar = mmake<FakeCookieJar>();
    auto old = mmake<MemoryStorageBackend>();
    old->Write("core.playerId", "old-player");
    old->Write("save.k", "{\"coins\":5}");

    auto backend = mmake<CookieStorageBackend>(jar, old);
    String value;
    ASSERT_TRUE(backend->Read("core.playerId", value));
    EXPECT_EQ(value, String("old-player"));

    backend->Write("save.k", "{\"coins\":6}");
    auto cookiesOnly = mmake<CookieStorageBackend>(jar, nullptr);
    ASSERT_TRUE(cookiesOnly->Read("save.k", value));
    EXPECT_EQ(value, String("{\"coins\":6}"));
}

TEST(CookieStorage, RemoveClearsCookiesAndMirror)
{
    auto jar = mmake<FakeCookieJar>();
    auto mirror = mmake<MemoryStorageBackend>();
    auto backend = mmake<CookieStorageBackend>(jar, mirror);
    backend->chunkSize = 100;

    backend->Write("save.k", LongJson(300));
    backend->Remove("save.k");

    EXPECT_EQ(jar->SizeOf("o2s."), 0);
    String value;
    EXPECT_FALSE(backend->Read("save.k", value));
    EXPECT_FALSE(mirror->Read("save.k", value));
}

TEST(CookieStorage, PlayerIdentityAndStorageRunOnIt)
{
    auto jar = mmake<FakeCookieJar>();
    String id;
    {
        BackendGuard guard(mmake<CookieStorageBackend>(jar, mmake<MemoryStorageBackend>()));
        id = o2PlayerIdentity.GetId();
    }

    BackendGuard guard(mmake<CookieStorageBackend>(jar, mmake<MemoryStorageBackend>()));
    EXPECT_EQ(o2PlayerIdentity.GetId(), id) << "the player id survives in cookies alone";
}
