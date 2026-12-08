#include "pr/semantic.h"

int prTestSemanticCApi(void);

// The public header compiled as C. A new tree is its root, a document.
int prTestSemanticCApi(void) {
    PrSemanticTree* tree = prSemanticTreeCreate(NULL);
    int result = prSemanticTreeNodeCount(tree) != 1 ||
        prSemanticTreeNodeDesc(tree, kPrSemanticRoot).role != PrSemanticRole_Document;
    prSemanticTreeDestroy(tree);
    prSemanticTreeDestroy(NULL);
    return result;
}
