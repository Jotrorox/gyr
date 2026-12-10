/* src/path.h: absolute paths and their roots, "/" and on Windows "X:/". */

#include "check.h"
#include "path.h"

int main(void)
{
	CHECK(path_root_len("/a/b") == 1);
	CHECK(path_root_len("/") == 1);
	CHECK(path_root_len("a/b") == 0);
	CHECK(path_root_len("./a") == 0);
	CHECK(path_root_len("") == 0);
	CHECK(path_root_len(NULL) == 0);
	CHECK(path_same_root("/a", "/b/c"));
	CHECK(!path_same_root("/a", "a"));
	CHECK(!path_same_root("a", "a"));
#ifdef _WIN32
	CHECK(path_root_len("C:/a") == 3);
	CHECK(path_root_len("c:\\a") == 3);
	CHECK(path_root_len("C:a") == 0);   /* relative to the drive's directory */
	CHECK(path_root_len("1:/a") == 0);
	CHECK(path_same_root("C:/a", "c:/b"));
	CHECK(!path_same_root("C:/a", "D:/a"));
	CHECK(!path_same_root("C:/a", "/a"));
#else
	CHECK(path_root_len("C:/a") == 0);   /* a relative name on POSIX */
#endif
	return CHECK_DONE();
}
