#include "pr/structured_field.h"

int prTestStructuredFieldCApi(void);

// The public header compiled as C.
int prTestStructuredFieldCApi(void) {
    PrStructuredField* field = NULL;
    int result = prStructuredFieldCreate(PR_SV("same-origin;report-to=\"x\""), PrStructuredFieldKind_Item, &field) !=
        PrStatus_Ok;
    if (field == NULL)
        return 1;
    const PrStructuredFieldItem* item = prStructuredFieldItem(field);
    result |= item->value.type != PrStructuredFieldBareItemType_Token;
    result |= prStructuredFieldParameter(item->parameters, item->parameterCount, PR_SV("report-to")) == NULL;
    prStructuredFieldDestroy(field);
    result |= prStructuredFieldCreate(PR_SV("a=1, b"), PrStructuredFieldKind_Dictionary, &field) != PrStatus_Ok;
    result |= field == NULL || prStructuredFieldMembers(field) == NULL || prStructuredFieldMemberCount(field) != 2;
    prStructuredFieldDestroy(field);
    return result;
}
