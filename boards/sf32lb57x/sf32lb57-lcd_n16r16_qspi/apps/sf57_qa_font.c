/* SPDX-License-Identifier: Apache-2.0 */
/* SF57 LCD QuickApp: keep FreeType's read-only MiSans face in NOR. */

#include <nuttx/config.h>
#include <arch/board/sf57_layout.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#define SF57_QA_FONT "/etc/data/font/MiSans-Regular.ttf"

FT_Error __real_FT_New_Face(FT_Library library, const char *path,
                            FT_Long index, FT_Face *face);

FT_Error __wrap_FT_New_Face(FT_Library library, const char *path,
                            FT_Long index, FT_Face *face)
{
  if (path && strcmp(path, SF57_QA_FONT) == 0)
    {
      int fd = open(path, O_RDONLY);
      if (fd >= 0)
        {
          struct stat st;
          uintptr_t base = 0;

          /* FIOC_XIPBASE returns the start of the file. Only the embedded
           * ROMFS is immutable and valid for the whole face lifetime.
           * Check both ends without adding an untrusted size to a pointer.
           */

          bool mapped = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
                        st.st_size > 0 && st.st_size <= SF57_APP_LIMIT &&
                        ioctl(fd, FIOC_XIPBASE, (unsigned long)&base) == 0 &&
                        base >= SF57_APP_BASE &&
                        base - SF57_APP_BASE <= SF57_APP_LIMIT - (uintptr_t)st.st_size;
          close(fd);
          if (mapped && FT_New_Memory_Face(library, (const FT_Byte *)base,
                                           (FT_Long)st.st_size, index, face) == 0)
            {
              return 0;
            }
        }
    }

  return __real_FT_New_Face(library, path, index, face);
}
