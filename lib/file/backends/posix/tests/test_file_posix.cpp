// The POSIX file system's backend, checked against the system's own view of the files that it writes.

#include "pr/file.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/harness_files.h"

#include "tools/harness/test.h"

#include <stdio.h>
#include <sys/stat.h>

using namespace harness;

TEST_CASE("a write keeps the mode of the file that it replaces, and gives a new file the umask's") {
    String directory = format("{}/write-mode", PR_FILE_TEST_DIR);
    REQUIRE(prFileDirectoryCreate(systemFiles(), directory, PrFileDirectoryMode_Shared));
    String path = format("{}/file", directory);
    char terminated[1024];
    snprintf(terminated, sizeof(terminated), "%.*s", int(path.view().size), path.data());
    mode_t was = umask(077);
    bool made = prFileWrite(systemFiles(), path, prStringBytes("first"));
    umask(was);
    REQUIRE(made);
    struct stat status;
    REQUIRE(stat(terminated, &status) == 0);
    CHECK((status.st_mode & 0777) == 0600);
    REQUIRE(chmod(terminated, 0640) == 0);
    REQUIRE(prFileWriteDurable(systemFiles(), path, prStringBytes("second")));
    REQUIRE(stat(terminated, &status) == 0);
    CHECK((status.st_mode & 0777) == 0640);
    CHECK(prFileRemove(systemFiles(), path));
    CHECK(prFileRemove(systemFiles(), directory));
}
