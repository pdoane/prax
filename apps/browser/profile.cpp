// The user's profile: the files that keep the user's favorites and history between runs.

#include "apps/browser/profile.h"

#include "pr/blob_ref.h"
#include "pr/file.h"
#include "pr/file_path.h"
#include "pr/string.h"
#include "pr/string_ops.h"

namespace browser {

bool profileRead(PrFileSystem* fs, PrStringView path, String* out) {
    BlobRef file = BlobRef::adopt(prFileOpen(fs, path));
    if (!file)
        return false;
    *out = prStringFromBytes(file.bytes());
    return true;
}

bool profileWrite(PrFileSystem* fs, PrStringView path, PrStringView text) {
    PrStringView parent = prFilePathParent(path);
    if (!parent.isEmpty())
        prFileDirectoryCreate(fs, parent, PrFileDirectoryMode_Shared);
    return prFileWrite(fs, path, prStringBytes(text));
}

} // namespace browser
