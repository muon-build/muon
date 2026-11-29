#include <windows.h>
#include <shlwapi.h>

int
main(void)
{
	return PathFileExistsA("C:\\") ? 0 : 1;
}
