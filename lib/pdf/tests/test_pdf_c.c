#include "pr/pdf.h"
#include "pr/pdf_content.h"
#include "pr/pdf_document.h"
#include "pr/pdf_draw.h"
#include "pr/pdf_file.h"
#include "pr/pdf_filter.h"
#include "pr/pdf_outline.h"
#include "pr/pdf_validate.h"
#include "pr/pdf_writer.h"

int prTestPdfCApi(void);

// The public headers compiled as C. A dictionary built in C writes as the syntax that names its entries.
int prTestPdfCApi(void) {
    PrPdfEntry entries[2];
    entries[0].key = PR_SV("Type");
    entries[0].value = prPdfValueFromName(PR_SV("Page"));
    entries[1].key = PR_SV("Count");
    entries[1].value = prPdfValueFromInteger(3);
    PrPdfValue dictionary = prPdfValueFromEntries(entries, 2);
    PrTextBuffer out = {0};
    prPdfValueWrite(&dictionary, &out);
    PrStringView text = prTextBufferView(&out);
    const char expected[] = "<< /Type /Page /Count 3 >>";
    int result = text.size != sizeof(expected) - 1;
    for (size_t i = 0; result == 0 && i < text.size; ++i)
        result = text.data[i] != expected[i];
    prTextBufferReset(&out);
    const PrPdfValue* count = prPdfDictionaryFind(&dictionary, PR_SV("Count"));
    result |= count == NULL || prPdfValueNumber(count) != 3;
    result |= prPdfFilterFromName(PR_SV("FlateDecode")) != PrPdfFilter_Flate;
    PrPdfWriterOptions options = prPdfWriterOptionsDefault();
    result |= options.xref != PrPdfXrefForm_Table;
    PrPdfFileOptions fileOptions = prPdfFileOptionsDefault();
    result |= fileOptions.diagnostics != NULL;
    PrPdfValidationOptions validationOptions = prPdfValidationOptionsDefault();
    result |= validationOptions.version.major != 0;
    result |= prPdfFindingKindSeverity(PrPdfFindingKind_UnknownKey) != PrPdfSeverity_Note;
    PrPdfBuilder* builder = prPdfBuilderCreate();
    prPdfBuilderBeginArray(builder);
    prPdfBuilderAdd(builder, prPdfValueFromNumber(1.5));
    PrPdfValue array = prPdfBuilderEnd(builder);
    result |= array.count != 1;
    prPdfBuilderDestroy(builder);
    result |= prPdfOperatorFromName(PR_SV("re")) != PrPdfOperator_re;
    PrPdfDocumentOptions documentOptions = prPdfDocumentOptionsDefault();
    result |= documentOptions.diagnostics != NULL;
    PrPdfDrawOptions drawOptions = prPdfDrawOptionsDefault();
    result |= drawOptions.textures != NULL;
    result |= prPdfMarkKey(2, 5) != (((uint64_t)2 << 32) | 5);
    result |= prPdfResourceName(PrPdfResource_XObject).size == 0;
    return result;
}
