#include "pr/blob.h"
#include "pr/compress.h"
#include "pr/compress_deflate.h"
#include "pr/integer.h"
#include "pr/pdf.h"
#include "pr/pdf_file.h"
#include "pr/pdf_validate.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace pr;

String decimal(uint64_t value) {
    char digits[kPrU64TextMaxBytes];
    return String(PrStringView{digits, prU64Format(value, digits, 10)});
}

// The text of a file whose objects are `objects`, numbered from 1, under a header of `version`, with a cross-reference
// table and a trailer of `trailer` and /Size.
String file(PrStringView version, Span<const PrStringView> objects, PrStringView trailer = "/Root 1 0 R") {
    String text("%PDF-");
    text.append(version).append("\n");
    Array<uint64_t> offsets;
    for (uint32_t i = 0; i < objects.count(); ++i) {
        offsets.push(text.count());
        text.append(decimal(i + 1)).append(" 0 obj\n").append(objects[i]).append("\nendobj\n");
    }
    uint64_t xref = text.count();
    text.append("xref\n0 ").append(decimal(objects.count() + 1)).append("\n0000000000 65535 f\r\n");
    for (uint64_t offset : offsets) {
        String digits = decimal(offset);
        String padded;
        padded.append(10 - uint32_t(digits.count()), '0');
        text.append(padded).append(digits).append(" 00000 n\r\n");
    }
    text.append("trailer\n<< /Size ").append(decimal(objects.count() + 1)).append(" ").append(trailer).append(" >>\n");
    text.append("startxref\n").append(decimal(xref)).append("\n%%EOF\n");
    return text;
}

// A file read and validated.
struct Validated {
    PrCompressCodecSet* codecs = nullptr;
    PrPdfFile* file = nullptr;
    PrPdfValidation* validation = nullptr;

    explicit Validated(PrStringView text, PrPdfVersion version = {}) {
        PrCompressCodec* deflate = prCompressDeflateCreate();
        codecs = prCompressCodecSetCreate(&deflate, 1);
        const PrBlob* blob = prBlobCopy(prStringBytes(text));
        REQUIRE(prPdfFileCreate(blob, codecs, nullptr, &file) == PrStatus_Ok);
        prBlobRelease(blob);
        PrPdfValidationOptions options = prPdfValidationOptionsDefault();
        options.version = version;
        validation = prPdfValidationCreate(file, &options);
    }
    ~Validated() {
        prPdfValidationDestroy(validation);
        prPdfFileDestroy(file);
        prCompressCodecSetDestroy(codecs);
    }

    uint32_t count() const { return prPdfValidationFindingCount(validation); }

    // The one finding, which the validation must have found alone.
    PrPdfFinding only() const {
        for (uint32_t i = 0; count() != 1 && i < count(); ++i) {
            PrPdfFinding finding = prPdfValidationFinding(validation, i);
            MESSAGE(prPdfFindingKindName(finding.kind), " ", finding.object.number, finding.path, " (", finding.type,
                ") ", finding.key, ": ", finding.detail);
        }
        REQUIRE(count() == 1);
        return prPdfValidationFinding(validation, 0);
    }

    // Returns true if the validation found a finding of `kind` about `key`.
    bool has(PrPdfFindingKind kind, PrStringView key) const {
        for (uint32_t i = 0; i < count(); ++i) {
            PrPdfFinding finding = prPdfValidationFinding(validation, i);
            if (finding.kind == kind && finding.key == key)
                return true;
        }
        return false;
    }

    PrStringView type(uint32_t number) const { return prPdfValidationObjectType(validation, PrPdfReference{number, 0}); }
};

// A catalog, a page tree and a page, whose page's dictionary has `page`'s entries and whose root's has `root`'s. The
// page inherits its resources from the root.
String document(PrStringView page = "/MediaBox [0 0 612 792]", PrStringView root = "", PrStringView catalog = "",
        PrStringView version = "1.7") {
    String catalogText("<< /Type /Catalog /Pages 2 0 R ");
    catalogText.append(catalog).append(" >>");
    String rootText("<< /Type /Pages /Kids [3 0 R] /Count 1 /Resources << >> ");
    rootText.append(root).append(" >>");
    String pageText("<< /Type /Page /Parent 2 0 R ");
    pageText.append(page).append(" >>");
    PrStringView objects[] = {catalogText, rootText, pageText};
    return file(version, objects);
}

// A file whose form has one field merged with its widget annotation, whose dictionary has `field`'s entries, and whose
// form dictionary has `formEntries`'s.
String form(PrStringView field, PrStringView formEntries) {
    String catalog("<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [4 0 R] ");
    catalog.append(formEntries).append(" >> >>");
    String fieldText("<< /Type /Annot /Subtype /Widget /Rect [0 0 10 10] /P 3 0 R /T (name) ");
    fieldText.append(field).append(" >>");
    PrStringView objects[] = {
        catalog,
        "<< /Type /Pages /Kids [3 0 R] /Count 1 /Resources << >> >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Annots [4 0 R] >>",
        fieldText,
    };
    return file("1.7", objects);
}

// A file of one page whose dictionary has `page`'s entries, and whose objects from 4 are `objects`.
String pageWith(PrStringView page, Span<const PrStringView> objects, PrStringView version = "1.7") {
    String pageText("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] ");
    pageText.append(page).append(" >>");
    Array<PrStringView> all;
    all.push("<< /Type /Catalog /Pages 2 0 R >>");
    all.push("<< /Type /Pages /Kids [3 0 R] /Count 1 /Resources << >> >>");
    all.push(pageText);
    for (PrStringView object : objects)
        all.push(object);
    return file(version, all.span());
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf validate: a valid document has no findings, and its objects have their types") {
    Validated validated(document());
    CHECK(validated.count() == 0);
    CHECK(validated.type(1) == "Catalog");
    CHECK(validated.type(2) == "PageTreeNodeRoot");
    CHECK(validated.type(3) == "PageObject");
    CHECK(validated.type(4).data == nullptr);
    CHECK(prPdfValidationVersion(validated.validation).minor == 7);
}

TEST_CASE("pdf validate: a link among several is chosen by the object's /Type") {
    // An annotation's /Subtype chooses among the many annotation types.
    PrStringView objects[] = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 /Resources << >> >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Annots [4 0 R 5 0 R] >>",
        "<< /Type /Annot /Subtype /Square /Rect [0 0 10 10] >>",
        "<< /Type /Annot /Subtype /Link /Rect [0 0 10 10] >>",
    };
    Validated validated(file("1.7", objects));
    CHECK(validated.count() == 0);
    CHECK(validated.type(4) == "AnnotSquare");
    CHECK(validated.type(5) == "AnnotLink");
}

TEST_CASE("pdf validate: a required key that is absent is found") {
    Validated validated(document(""));
    PrPdfFinding finding = validated.only();
    CHECK(finding.kind == PrPdfFindingKind_RequiredMissing);
    CHECK(finding.object.number == 3);
    CHECK(finding.type == "PageObject");
    CHECK(finding.key == "MediaBox");
}

TEST_CASE("pdf validate: a page inherits a required key from its page tree") {
    Validated validated(document("", "/MediaBox [0 0 612 792]"));
    CHECK(validated.count() == 0);
}

TEST_CASE("pdf validate: a value of the wrong type is found") {
    Validated validated(document("/MediaBox [0 0 612 792] /Rotate /Left"));
    PrPdfFinding finding = validated.only();
    CHECK(finding.kind == PrPdfFindingKind_WrongType);
    CHECK(finding.key == "Rotate");
}

TEST_CASE("pdf validate: a rectangle that is not four numbers is the wrong type") {
    Validated validated(document("/MediaBox [0 0 612]"));
    PrPdfFinding finding = validated.only();
    CHECK(finding.kind == PrPdfFindingKind_WrongType);
    CHECK(finding.key == "MediaBox");
}

TEST_CASE("pdf validate: a value outside the possible values is found") {
    Validated validated(document("/MediaBox [0 0 612 792] /Rotate 45"));
    PrPdfFinding finding = validated.only();
    CHECK(finding.kind == PrPdfFindingKind_WrongValue);
    CHECK(finding.key == "Rotate");
}

TEST_CASE("pdf validate: a value that the model's special case rules out is found") {
    // A font's /Widths has a width for each code from /FirstChar to /LastChar.
    PrStringView objects[] = {
        "<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman /FirstChar 32 /LastChar 33 /Widths [250] >>",
    };
    Validated validated(pageWith("/Resources << /Font << /F1 4 0 R >> >>", objects));
    PrPdfFinding finding = validated.only();
    CHECK(finding.kind == PrPdfFindingKind_Constraint);
    CHECK(finding.key == "Widths");
}

TEST_CASE("pdf validate: a /PieceInfo without /LastModified is one finding") {
    // The model requires the /LastModified of a page or a form XObject that has a /PieceInfo (ISO 32000-2, Table 31 and
    // Table 93), and states it again as a condition on /PieceInfo, which the generator corrects.
    {
        Validated validated(document("/MediaBox [0 0 612 792] /PieceInfo << >>"));
        PrPdfFinding finding = validated.only();
        CHECK(finding.kind == PrPdfFindingKind_RequiredMissing);
        CHECK(finding.object.number == 3);
        CHECK(finding.key == "LastModified");
    }
    // A Type 1 form, and the appearances of a printer's mark and of a trap network.
    struct Case {
        PrStringView type;
        PrStringView page;
        PrStringView form;
        PrStringView annotation;
    };
    Case cases[] = {
        {"XObjectFormType1", "/Resources << /XObject << /X1 4 0 R >> >>", "", "null"},
        {
            "XObjectFormPrinterMark", "/Annots [5 0 R]", "",
            "<< /Type /Annot /Subtype /PrinterMark /Rect [0 0 10 10] /F 4 /AS /N /AP << /N 4 0 R >> >>",
        },
        {
            "XObjectFormTrapNet", "/Annots [5 0 R]", "/PCM /DeviceCMYK",
            "<< /Type /Annot /Subtype /TrapNet /Rect [0 0 10 10] /F 68 /AS /N /LastModified (D:2024) /AP << /N 4 0 R >> >>",
        },
    };
    for (const Case& at : cases) {
        String form("<< /Type /XObject /Subtype /Form /BBox [0 0 10 10] /Resources << >> /PieceInfo << >> /Length 0 ");
        form.append(at.form).append(" >>\nstream\n\nendstream");
        PrStringView objects[] = {form, at.annotation};
        Validated validated(pageWith(at.page, objects));
        PrPdfFinding finding = validated.only();
        CHECK(finding.kind == PrPdfFindingKind_RequiredMissing);
        CHECK(finding.object.number == 4);
        CHECK(finding.type == at.type);
        CHECK(finding.key == "LastModified");
    }
}

TEST_CASE("pdf validate: a direct value that must be indirect is found, with its path") {
    PrStringView objects[] = {"<< /Type /Catalog /Pages << /Type /Pages /Kids [] /Count 0 >> >>"};
    Validated validated(file("1.7", objects));
    PrPdfFinding finding = validated.only();
    CHECK(finding.kind == PrPdfFindingKind_MustBeIndirect);
    CHECK(finding.object.number == 1);
    CHECK(finding.type == "Catalog");
    CHECK(finding.key == "Pages");
}

TEST_CASE("pdf validate: a finding in a direct dictionary names its path from the object") {
    Validated validated(document("/MediaBox [0 0 612 792] /Resources << /Font << /F1 << /Type /Font >> >> >>"));
    CHECK(validated.count() != 0);
    bool found = false;
    for (uint32_t i = 0; i < validated.count(); ++i) {
        PrPdfFinding finding = prPdfValidationFinding(validated.validation, i);
        found |= finding.object.number == 3 && finding.path == "/Resources/Font/F1" &&
            finding.kind == PrPdfFindingKind_RequiredMissing;
    }
    CHECK(found);
}

TEST_CASE("pdf validate: an indirect value that must be direct is found") {
    // The catalog's /Extensions is direct (ISO 32000-2, 7.12.1).
    PrStringView objects[] = {
        "<< /Type /Catalog /Pages 2 0 R /Extensions 3 0 R >>",
        "<< /Type /Pages /Kids [] /Count 0 >>",
        "<< >>",
    };
    Validated validated(file("1.7", objects));
    PrPdfFinding finding = validated.only();
    CHECK(finding.kind == PrPdfFindingKind_MustBeDirect);
    CHECK(finding.type == "Catalog");
    CHECK(finding.key == "Extensions");
}

TEST_CASE("pdf validate: an object reached as two types is found") {
    // The page is also named as a font.
    Validated validated(document("/MediaBox [0 0 612 792] /Resources << /Font << /F1 3 0 R >> >>"));
    CHECK(validated.has(PrPdfFindingKind_TypeConflict, "F1"));
    CHECK(validated.type(3) == "PageObject");
}

TEST_CASE("pdf validate: a field merged with its widget annotation is checked as both") {
    {
        Validated validated(form("/FT /Tx", "/DA (/Helv 0 Tf 0 g)"));
        CHECK(validated.count() == 0);
    }
    {
        // /F is the widget's, /MaxLen the field's.
        Validated validated(form("/FT /Tx /F /Print /MaxLen (8)", "/DA (/Helv 0 Tf 0 g)"));
        CHECK(validated.count() == 2);
        CHECK(validated.has(PrPdfFindingKind_WrongType, "F"));
        CHECK(validated.has(PrPdfFindingKind_WrongType, "MaxLen"));
    }
}

TEST_CASE("pdf validate: an object that a link for any dictionary reaches first has the type that another gives") {
    // The structure element's object reference reaches the annotation before the page does, deeper in its tree.
    PrStringView objects[] = {
        "<< /Type /Catalog /StructTreeRoot 5 0 R /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [8 0 R] /Count 1 /Resources << >> >>",
        "<< /Type /Page /Parent 8 0 R /MediaBox [0 0 612 792] /Annots [4 0 R] >>",
        "<< /Type /Annot /Subtype /Link /Rect [0 0 10 10] >>",
        "<< /Type /StructTreeRoot /K 6 0 R >>",
        "<< /Type /StructElem /S /Link /P 5 0 R /K << /Type /OBJR /Obj 4 0 R /Pg 3 0 R >> >>",
        "null",
        "<< /Type /Pages /Parent 2 0 R /Kids [3 0 R] /Count 1 >>",
    };
    Validated validated(file("1.7", objects));
    CHECK(validated.count() == 0);
    CHECK(validated.type(4) == "AnnotLink");
}

TEST_CASE("pdf validate: a text field inherits /DA from the form") {
    {
        Validated validated(form("/FT /Tx", "/DA (/Helv 0 Tf 0 g)"));
        CHECK(validated.count() == 0);
    }
    {
        Validated validated(form("/FT /Tx", ""));
        PrPdfFinding finding = validated.only();
        CHECK(finding.kind == PrPdfFindingKind_RequiredMissing);
        CHECK(finding.key == "DA");
    }
}

TEST_CASE("pdf validate: a button field does not require /DA") {
    // Only a field that contains variable text requires /DA (ISO 32000-2, 12.7.4.3), which the model requires of a
    // button too, and the generator corrects.
    PrStringView buttons[] = {
        "/FT /Btn /Ff 65536",                       // a pushbutton
        "/FT /Btn /V /Off /AS /Off",                // a check box
        "/FT /Btn /Ff 49152 /V /Off /AS /Off",      // a radio button
    };
    for (PrStringView button : buttons) {
        Validated validated(form(button, ""));
        CHECK(validated.count() == 0);
    }
}

TEST_CASE("pdf validate: a thumbnail has a stream's entries from their versions") {
    // A thumbnail's /Length, /Filter and /DecodeParms are from PDF 1.0 and its /F, /FFilter and /FDecodeParms from PDF
    // 1.2, as any stream's (ISO 32000-2, Table 5), which the model gives as PDF 1.3 and the generator corrects.
    PrStringView thumbnails[] = {
        "<< /Width 1 /Height 1 /ColorSpace /DeviceGray /BitsPerComponent 8 /Filter /FlateDecode "
            "/DecodeParms << /Predictor 1 >> /Length 0 >>\nstream\n\nendstream",
        "<< /Width 1 /Height 1 /ColorSpace /DeviceGray /BitsPerComponent 8 /F (thumbnail) /FFilter /FlateDecode "
            "/FDecodeParms << /Predictor 1 >> /Length 0 >>\nstream\n\nendstream",
    };
    for (PrStringView thumbnail : thumbnails) {
        PrStringView objects[] = {thumbnail};
        Validated validated(pageWith("/Thumb 4 0 R", objects, "1.2"));
        CHECK(validated.count() == 0);
        CHECK(validated.type(4) == "Thumbnail");
    }
}

TEST_CASE("pdf validate: a text annotation's icon may have any name") {
    // A reader supports at least the seven standard names (ISO 32000-2, 12.5.6.4), which the model gives as the only
    // names, and the generator corrects.
    PrStringView objects[] = {"<< /Type /Annot /Subtype /Text /Rect [0 0 10 10] /Name /Prax >>"};
    Validated validated(pageWith("/Annots [4 0 R]", objects));
    CHECK(validated.count() == 0);
    CHECK(validated.type(4) == "AnnotText");
}

TEST_CASE("pdf validate: an element of a group that repeats may be omitted if it is optional") {
    // Each attribute object may be followed by a revision number.
    PrStringView objects[] = {
        "<< /Type /Catalog /Pages 2 0 R /StructTreeRoot 4 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 /Resources << >> >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] >>",
        "<< /Type /StructTreeRoot /K 5 0 R >>",
        "<< /Type /StructElem /S /P /P 4 0 R /A [<< /O /Layout /Placement /Block >> << /O /Layout /Placement /Inline >> 0] >>",
    };
    Validated validated(file("1.7", objects));
    CHECK(validated.count() == 0);
    CHECK(validated.type(5) == "StructElem");
}

TEST_CASE("pdf validate: a key is gated by the file's version") {
    // /Lang is from PDF 1.4.
    String text = document("/MediaBox [0 0 612 792]", "", "/Lang (en)", "1.3");
    {
        Validated validated(text);
        PrPdfFinding finding = validated.only();
        CHECK(finding.kind == PrPdfFindingKind_NewerVersion);
        CHECK(finding.key == "Lang");
    }
    {
        Validated validated(text, PrPdfVersion{1, 4});
        CHECK(validated.count() == 0);
    }
}

TEST_CASE("pdf validate: the catalog's /Version raises the file's version") {
    Validated validated(document("/MediaBox [0 0 612 792]", "", "/Lang (en) /Version /1.4", "1.3"));
    CHECK(validated.count() == 0);
    CHECK(prPdfValidationVersion(validated.validation).minor == 4);
}

TEST_CASE("pdf validate: a deprecated key is found") {
    // A page's /ID is deprecated in PDF 2.0 with web capture (14.10), by the PDF Association's erratum (pdf-issues
    // #619).
    Validated validated(document("/MediaBox [0 0 612 792] /ID (x)", "", "", "2.0"));
    CHECK(validated.has(PrPdfFindingKind_Deprecated, "ID"));
}

TEST_CASE("pdf validate: a key that the model does not define is a note") {
    Validated validated(document("/MediaBox [0 0 612 792] /Prax 1"));
    PrPdfFinding finding = validated.only();
    CHECK(finding.kind == PrPdfFindingKind_UnknownKey);
    CHECK(finding.key == "Prax");
    CHECK(prPdfFindingKindSeverity(finding.kind) == PrPdfSeverity_Note);
}

