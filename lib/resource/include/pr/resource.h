// Resources: the files that a program is packaged with, which it reads by name.
//
// A program's build declares its resources and stages them where its platform keeps a program's files (pr_resources):
// in an application bundle's resources on Apple's platforms, in the page's file system on the web, beside the
// executable elsewhere, and in an application package's assets on a platform that has them. A resource is reached by
// its name alone, never by a path of a file system, since a platform need not keep resources as files. Resources are
// only read: they are what the program was packaged with, and the platform may share them between its runs.
//
// A program's resources are a table of functions (pr/resource_backend.h). A program creates its platform's
// (pr/resource_select.h) and hands them to what reads resources. A resource is read as a blob, as a file is, so that
// what keeps bytes need not know where they came from. Every function of resources may be called from any number of
// threads at once.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A program's resources, created by prResourcesCreate (pr/resource_select.h) or by a backend's constructor.
typedef struct PrResources PrResources;

// Frees `resources`. A blob that they opened stays valid.
void prResourcesDestroy(PrResources* PR_NULLABLE resources);

// Returns a blob of the bytes of the resource `name`, which the caller releases (prBlobRelease). The resources either
// map the resource or read it, and an empty resource gives a blob of no bytes. A name is a relative path whose parts a
// slash separates, as in "font_bundle/Tinos-Regular.ttf", confined to the resources (prFilePathIsConfined). Returns
// null if `name` is not confined or the program has no such resource.
const PrBlob* PR_NULLABLE prResourcesOpen(PrResources* resources, PrStringView name);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
