// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The record of an unexpected failure for the next shell
// (compositor/src/incident.h, docs/post-crash-notification.md).

extern "C" {
#include "incident.h"
#include "path_security.h"
}

#include <gtest/gtest.h>
#include "privatetemp.h"
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {

const char *const BOOT = "0123abcd-0123-abcd-0123-abcd0123abcd";

class Incident : public ::testing::Test {
protected:
    void SetUp() override
    {
        root = vela::test::privateTempDirectory("incident");
        fd = open(root.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
        ASSERT_GE(fd, 0);
        setenv("TZ", "UTC-1", 1); // +01:00 east of Greenwich, as POSIX writes it
        tzset();
    }
    void TearDown() override
    {
        close(fd);
        std::filesystem::remove_all(root);
    }
    std::string path(const char *name = "vela-incident-wayland-1") const { return root + "/" + name; }
    std::map<std::string, std::string> fields(const char *name = "vela-incident-wayland-1") const
    {
        std::ifstream in(path(name));
        std::string line;
        std::getline(in, line);
        EXPECT_EQ(line, "vela-incident 1");
        std::map<std::string, std::string> out;
        while (std::getline(in, line)) {
            const auto equals = line.find('=');
            out[line.substr(0, equals)] = line.substr(equals + 1);
        }
        return out;
    }

    std::string root;
    int fd = -1;
};

} // namespace

TEST_F(Incident, RecordsAPrivateVersionedRecord)
{
    ASSERT_TRUE(
        vela_incident_record_at(fd, "wayland-1", "compositor", "signal Segmentation fault", 1764421392, BOOT, 4242));
    struct stat info { };
    ASSERT_EQ(lstat(path().c_str(), &info), 0);
    EXPECT_TRUE(S_ISREG(info.st_mode));
    EXPECT_EQ(info.st_mode & 0777, 0600);
    auto record = fields();
    EXPECT_EQ(record["component"], "compositor");
    EXPECT_EQ(record["reason"], "signal Segmentation fault");
    EXPECT_EQ(record["time"], "2025-11-29T14:03:12+01:00");
    EXPECT_EQ(record["first"], record["time"]);
    EXPECT_EQ(record["count"], "1");
    EXPECT_EQ(record["boot"], "0123abcd0123abcd0123abcd0123abcd");
    EXPECT_EQ(record["id"].size(), 32u);
    EXPECT_EQ(record["session"], "4242");
    // Nothing left behind but the record.
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root), {}), 1);
}

TEST_F(Incident, RepeatedFailuresMakeOneRecord)
{
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-1", "compositor", "signal Aborted", 1000, BOOT, 0));
    const auto first = fields();
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-1", "shell", "code 1", 1060, BOOT, 0));
    const auto second = fields();
    EXPECT_EQ(second.at("id"), first.at("id"));
    EXPECT_EQ(second.at("count"), "2");
    EXPECT_EQ(second.at("first"), first.at("time"));
    EXPECT_EQ(second.at("component"), "shell");
    EXPECT_NE(second.at("time"), first.at("time"));
    // Told and taken by the shell: the next failure is a new incident.
    ASSERT_EQ(rename(path().c_str(), path("vela-incident-wayland-1.taken").c_str()), 0);
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-1", "shell", "code 1", 1120, BOOT, 0));
    EXPECT_NE(fields().at("id"), first.at("id"));
    EXPECT_EQ(fields().at("count"), "1");
}

TEST_F(Incident, SessionsNeverShareARecord)
{
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-1", "shell", "code 1", 1000, BOOT, 0));
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-2", "shell", "code 1", 1000, BOOT, 0));
    EXPECT_EQ(fields().at("count"), "1");
    EXPECT_TRUE(std::filesystem::exists(path("vela-incident-wayland-2")));
    vela_incident_remove_at(fd, "wayland-2");
    EXPECT_FALSE(std::filesystem::exists(path("vela-incident-wayland-2")));
    EXPECT_TRUE(std::filesystem::exists(path()));
}

TEST_F(Incident, RefusesWhatIsNotARecord)
{
    for (const char *display : { "", "..", "../wayland-1", "a/b" }) {
        EXPECT_FALSE(vela_incident_record_at(fd, display, "shell", "code 1", 1000, BOOT, 0)) << display;
    }
    EXPECT_FALSE(vela_incident_record_at(fd, "wayland-1", "firefox", "code 1", 1000, BOOT, 0));
    EXPECT_FALSE(vela_incident_record_at(-1, "wayland-1", "shell", "code 1", 1000, BOOT, 0));
    EXPECT_TRUE(std::filesystem::is_empty(root));
    // A symlink in the record's place is replaced, never followed.
    const std::string outside = root + "-outside";
    std::ofstream(outside) << "untouched";
    ASSERT_EQ(symlink(outside.c_str(), path().c_str()), 0);
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-1", "shell", "code 1", 1000, BOOT, 0));
    std::stringstream kept;
    kept << std::ifstream(outside).rdbuf();
    EXPECT_EQ(kept.str(), "untouched");
    EXPECT_FALSE(std::filesystem::is_symlink(path()));
    std::filesystem::remove(outside);
}

TEST_F(Incident, ReasonStaysOneLineAndAMalformedRecordStartsAnew)
{
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-1", "shell", "code 1\ncomponent=evil", 1000, BOOT, 0));
    auto record = fields();
    EXPECT_EQ(record["component"], "shell");
    EXPECT_EQ(record["reason"], "code 1?component=evil");
    std::ofstream(path()) << "vela-incident 1\nid=nothex\ncount=5\nfirst=x\n";
    chmod(path().c_str(), 0600);
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-1", "shell", "code 1", 1000, BOOT, 0));
    EXPECT_EQ(fields().at("count"), "1");
    // A boot ID that isn't one is said to be unknown.
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-2", "shell", "code 1", 1000, "not-a-boot", 0));
    std::ifstream in(path("vela-incident-wayland-2"));
    std::string text((std::istreambuf_iterator<char>(in)), {});
    EXPECT_NE(text.find("\nboot=unknown\n"), std::string::npos);
    // Without a supervisor, or not a PID: no session.
    EXPECT_NE(text.find("\nsession=0\n"), std::string::npos);
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-3", "shell", "code 1", 1000, BOOT, -5));
    EXPECT_EQ(fields("vela-incident-wayland-3").at("session"), "0");
}

TEST_F(Incident, RemovingTheSessionTakesTheShellsCopyToo)
{
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-1", "shell", "code 1", 1000, BOOT, 0));
    ASSERT_EQ(rename(path().c_str(), path("vela-incident-wayland-1.taken").c_str()), 0);
    ASSERT_TRUE(vela_incident_record_at(fd, "wayland-1", "shell", "code 1", 1000, BOOT, 0));
    vela_incident_remove_at(fd, "wayland-1");
    EXPECT_TRUE(std::filesystem::is_empty(root));
}
