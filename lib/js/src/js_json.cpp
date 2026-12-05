// JSON: parse and stringify, over lib/json's reader and writer.
//
// ecma262 - https://tc39.es/ecma262/#sec-json-object

#include "js/src/js_json.h"

#include "pr/json.h"
#include "pr/sort.h"

#include "js/src/js_builtins.h"
#include "js/src/js_interp.h"
#include "js/src/js_object.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

JsKey keyOfText(JsHeap* heap, PrStringView text) {
    return jsKeyOf(heap, jsStringFromText(heap, text));
}

// What a parse keeps for a reviver (JSON Parse Records of https://tc39.es/proposal-json-parse-with-source): the
// document, the text that it was read from, and the object that each of its arrays and objects became, by its index.
struct Parse {
    const PrJson* document;
    PrStringView text;
    JsArrayObject* PR_NULLABLE made;    // a hole for each value that is no array or object
};

// The value of a document's primitive value at `index`.
PrJsValue primitiveOf(JsHeap* heap, const PrJson* document, PrJsonValueIndex index) {
    switch (prJsonKind(document, index)) {
        case PrJsonKind_Null:
            return kJsNull;
        case PrJsonKind_False:
            return jsBool(false);
        case PrJsonKind_True:
            return jsBool(true);
        case PrJsonKind_Number:
            return jsNumber(prJsonNumber(document, index, 0));
        default:
            return jsCellValue(jsStringFromText(heap, prJsonString(document, index)));
    }
}

// Makes the value of a document's value at `index`, and its contents, which `made` records if a reviver will read them.
// An array or an object is a level of the native stack (jsStackLevel), past which this throws a RangeError and returns
// false, as a document of any depth parses.
bool valueOf(JsRealm* realm, const PrJson* document, PrJsonValueIndex index, JsArrayObject* PR_NULLABLE made, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    PrJsonKind kind = prJsonKind(document, index);
    if (kind != PrJsonKind_Array && kind != PrJsonKind_Object) {
        *out = primitiveOf(heap, document, index);
        return true;
    }
    return jsStackLevel(realm, [&] {
        if (kind == PrJsonKind_Array) {
            JsObject* array = jsArrayCreate(heap, realm, 0);
            if (made != nullptr)
                made->elements.data[index] = jsCellValue(array);
            for (PrJsonValueIndex i = prJsonFirst(document, index); i != kPrJsonMissing;
                    i = prJsonAfter(document, index, i)) {
                PrJsValue element = kJsUndefined;
                if (!valueOf(realm, document, i, made, &element))
                    return false;
                jsArrayPush(array, element);
            }
            *out = jsCellValue(array);
            return true;
        }
        // A key that repeats keeps its first place and takes its last value, as CreateDataProperty
        // (ecma262/#sec-createdataproperty) does.
        JsObject* object = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
        if (made != nullptr)
            made->elements.data[index] = jsCellValue(object);
        for (PrJsonValueIndex i = prJsonFirst(document, index); i != kPrJsonMissing; i = prJsonAfter(document, index, i)) {
            JsKey key = keyOfText(heap, prJsonString(document, i));
            PrJsValue member = kJsUndefined;
            if (!valueOf(realm, document, i + 1, made, &member))
                return false;
            jsDefineOwn(heap, object, key, member, JsPropertyFlag_Default);
        }
        *out = jsCellValue(object);
        return true;
    });
}

// An object's member's key and the index of the value that the parse gave it.
struct Entry {
    JsKey key;
    PrJsonValueIndex value;
};

bool entryBefore(const Entry& a, const Entry& b) {
    if (a.key.isIndex != b.key.isIndex)
        return a.key.isIndex;
    return a.key.value < b.key.value;
}

// The entries of a parsed object, by key, each with the value of the last member of its key, which the object took.
void entriesOf(JsHeap* heap, const PrJson* document, PrJsonValueIndex object, RawArray<Entry>* out) {
    for (PrJsonValueIndex i = prJsonFirst(document, object); i != kPrJsonMissing; i = prJsonAfter(document, object, i))
        out->push({keyOfText(heap, prJsonString(document, i)), i + 1});
    // A stable sort keeps the members of a key in order, and the last of each run stays.
    stableSortItems(out->span(), entryBefore);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < out->count; ++i) {
        bool last = i + 1 == out->count || entryBefore(out->data[i], out->data[i + 1]);
        if (last)
            out->data[kept++] = out->data[i];
    }
    out->count = kept;
}

// The index of the value of a key among an object's entries, or kPrJsonMissing.
PrJsonValueIndex entryOf(const RawArray<Entry>& entries, JsKey key) {
    Entry wanted = {key, 0};
    uint32_t low = 0;
    uint32_t high = entries.count;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2;
        if (entryBefore(entries.data[mid], wanted))
            low = mid + 1;
        else
            high = mid;
    }
    if (low < entries.count && !entryBefore(wanted, entries.data[low]))
        return entries.data[low].value;
    return kPrJsonMissing;
}

// CreateDataProperty (ecma262/#sec-createdataproperty), whose failure is no exception.
bool createDataProperty(JsRealm* realm, JsObject* object, JsKey key, PrJsValue value) {
    JsDescriptor descriptor = {
        .fields = JsDescriptorField_Value | JsDescriptorField_Writable | JsDescriptorField_Enumerable |
            JsDescriptorField_Configurable,
        .writable = true,
        .enumerable = true,
        .configurable = true,
        .value = value,
    };
    bool done = false;
    return jsDefineOwnProperty(realm, object, key, descriptor, &done);
}

// A value that InternalizeJSONProperty (ecma262/#sec-internalizejsonproperty) revives: its holder and key, its record
// in the parse, or kPrJsonMissing, and the walk's place among its contents, which revive before the reviver is called
// on it. The values form an explicit stack, so that a tree of any depth revives without native recursion.
struct ReviveFrame {
    JsObject* holder;
    JsKey key;
    PrJsonValueIndex record;
    uint32_t mark;                          // the scope's count before the value's own entries
    PrJsValue value;
    JsObject* context;                      // the reviver's third argument, with a primitive's source text
    JsObject* PR_NULLABLE object;           // the value, if it is an object, whose contents revive first
    PrJsonValueIndex container;             // the object's record, if the object is still the parse's
    bool isArray;
    uint64_t count;                         // an array's length before its first element, or the number of keys
    uint64_t next;                          // the element or key that revives next
    PrJsonValueIndex nextRecord;            // an array's next element's record, or kPrJsonMissing
    RawArray<JsKey> keys;                   // an object's own enumerable string keys
    RawArray<PrJsonValueIndex> records;     // the record of each key in the parse, or kPrJsonMissing
};

// Starts the value of `frame`: reads it from its holder, makes its context, and, for an object, lists the contents that
// revive first. A value that is still the one that the parse made at its record has the parse's record, whose context
// gives a primitive's source text.
bool startRevive(JsRealm* realm, const Parse& parse, ReviveFrame* frame) {
    JsHeap* heap = realm->heap;
    frame->mark = heap->scope.count;
    if (!jsGet(realm, jsCellValue(frame->holder), frame->key, &frame->value))
        return false;
    jsScopeKeep(heap, frame->value);
    frame->context = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    jsScopeKeep(heap, jsCellValue(frame->context));
    frame->container = kPrJsonMissing;
    if (frame->record != kPrJsonMissing) {
        PrJsonKind kind = prJsonKind(parse.document, frame->record);
        if (kind == PrJsonKind_Array || kind == PrJsonKind_Object) {
            if (jsSameValue(parse.made->elements.data[frame->record], frame->value))
                frame->container = frame->record;
        } else if (jsSameValue(primitiveOf(heap, parse.document, frame->record), frame->value)) {
            PrJsonSpan span = prJsonSource(parse.document, frame->record);
            PrStringView source = {parse.text.data + span.offset, span.size};
            jsDefineOwn(heap, frame->context, keyOfText(heap, "source"), jsCellValue(jsStringFromText(heap, source)),
                JsPropertyFlag_Default);
        }
    }
    frame->object = jsObjectOf(frame->value);
    if (frame->object == nullptr)
        return true;
    if (!jsIsArray(realm, frame->value, &frame->isArray))
        return false;
    // An array's elements are revived by index, each in turn, as many as its length said before the first: no list of
    // them is made, however long the array claims to be.
    if (frame->isArray) {
        if (!jsLengthOfArrayLike(realm, frame->object, &frame->count))
            return false;
        frame->nextRecord = kPrJsonMissing;
        if (frame->container != kPrJsonMissing)
            frame->nextRecord = prJsonFirst(parse.document, frame->container);
        return true;
    }
    if (!jsOwnKeysFiltered(realm, frame->object, JsKeyFilter_Strings | JsKeyFilter_Enumerable, &frame->keys))
        return false;
    RawArray<Entry> entries{};
    if (frame->container != kPrJsonMissing)
        entriesOf(heap, parse.document, frame->container, &entries);
    for (uint32_t i = 0; i < frame->keys.count; ++i)
        frame->records.push(entries.count != 0 ? entryOf(entries, frame->keys.data[i]) : kPrJsonMissing);
    entries.reset();
    frame->count = frame->keys.count;
    return true;
}

// InternalizeJSONProperty (ecma262/#sec-internalizejsonproperty) of the member `key` of `holder`, whose value the parse
// made at `record`: calls the reviver on each value of the tree, its contents first, with each value's holder as its
// receiver, and keeps what it returns as the member, or deletes the member for undefined. Writes what the reviver gives
// for the value itself.
bool internalize(JsRealm* realm, const Parse& parse, JsObject* holder, JsKey key, PrJsValue reviver,
        PrJsonValueIndex record, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    RawArray<ReviveFrame> frames{};
    frames.push(ReviveFrame{.holder = holder, .key = key, .record = record});
    bool ok = startRevive(realm, parse, &frames.last());
    while (ok) {
        ReviveFrame& frame = frames.last();
        if (frame.object != nullptr && frame.next < frame.count) {
            JsKey childKey = frame.isArray ? jsKeyOfIndex(heap, frame.next) : frame.keys.data[frame.next];
            PrJsonValueIndex childRecord = frame.isArray ? frame.nextRecord : frame.records.data[frame.next];
            if (frame.isArray && frame.nextRecord != kPrJsonMissing)
                frame.nextRecord = prJsonAfter(parse.document, frame.container, frame.nextRecord);
            ++frame.next;
            JsObject* object = frame.object;
            frames.push(ReviveFrame{.holder = object, .key = childKey, .record = childRecord});
            ok = startRevive(realm, parse, &frames.last());
            continue;
        }
        PrJsValue result = kJsUndefined;
        PrJsValue args[3] = {jsKeyValue(heap, frame.key), frame.value, jsCellValue(frame.context)};
        ok = jsCall(realm, reviver, jsCellValue(frame.holder), args, 3, &result);
        if (!ok)
            break;
        // The value is done, and its scope's entries go, but for what the reviver gave.
        JsKey doneKey = frame.key;
        jsScopeRestore(heap, frame.mark);
        jsScopeKeep(heap, result);
        frame.keys.reset();
        frame.records.reset();
        frames.pop();
        if (frames.count == 0) {
            *out = result;
            break;
        }
        JsObject* parent = frames.last().object;
        bool deleted = false;
        if (jsIsUndefined(result))
            ok = jsDeleteProperty(realm, parent, doneKey, false, &deleted);
        else
            ok = createDataProperty(realm, parent, doneKey, result);
    }
    for (ReviveFrame& frame : frames) {
        frame.keys.reset();
        frame.records.reset();
    }
    frames.reset();
    return ok;
}

// JSON.parse (ecma262/#sec-json.parse).
bool jsonParse(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsString* source = nullptr;
    if (!jsToString(realm, jsArg(call, 0), &source))
        return false;
    jsScopeKeep(heap, jsCellValue(source));
    PrJsValue reviver = jsArg(call, 1);
    JsObject* function = jsObjectOf(reviver);
    if (function == nullptr || !jsIsCallable(function))
        return jsJsonParse(realm, jsStringView(source), &call->result);
    PrJson* document = prJsonCreate();
    Parse parse = {.document = document, .text = jsStringView(source)};
    if (!prJsonParseWtf8(document, parse.text, UINT32_MAX, nullptr)) {
        prJsonDestroy(document);
        return jsThrow(realm, PrJsErrorKind_SyntaxError, "JSON.parse found text that is not JSON");
    }
    JsArrayObject* made = jsAs<JsArrayObject>(jsArrayCreate(heap, realm, 0));
    jsScopeKeep(heap, jsCellValue(made));
    made->elements.resize(prJsonValueCount(document));
    for (uint32_t i = 0; i < made->elements.count; ++i)
        made->elements.data[i] = kJsHole;
    parse.made = made;
    PrJsValue value = kJsUndefined;
    if (!valueOf(realm, document, 0, made, &value)) {
        prJsonDestroy(document);
        return false;
    }
    JsObject* root = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    jsScopeKeep(heap, jsCellValue(root));
    JsKey empty = keyOfText(heap, "");
    jsDefineOwn(heap, root, empty, value, JsPropertyFlag_Default);
    bool ok = internalize(realm, parse, root, empty, reviver, 0, &call->result);
    prJsonDestroy(document);
    return ok;
}

// The characters that JSON.rawJSON's text cannot begin or end with: JSON's white space.
bool jsonSpace(char c) {
    return c == '\t' || c == '\n' || c == '\r' || c == ' ';
}

// JSON.rawJSON (https://tc39.es/proposal-json-parse-with-source/#sec-json.rawjson): a frozen object with no prototype
// whose rawJSON is the text of a JSON value that is no array or object, which stringify writes as it is.
bool jsonRawJson(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsString* string = nullptr;
    if (!jsToString(realm, jsArg(call, 0), &string))
        return false;
    PrStringView text = jsStringView(string);
    if (text.size == 0 || jsonSpace(text.data[0]) || jsonSpace(text.data[text.size - 1]))
        return jsThrow(realm, PrJsErrorKind_SyntaxError, "JSON.rawJSON's text is empty or begins or ends with space");
    PrJson* document = prJsonCreate();
    bool parsed = prJsonParseWtf8(document, text, kPrJsonMaxDepth, nullptr);
    PrJsonKind kind = prJsonKind(document, 0);
    prJsonDestroy(document);
    if (!parsed || kind == PrJsonKind_Array || kind == PrJsonKind_Object)
        return jsThrow(realm, PrJsErrorKind_SyntaxError, "JSON.rawJSON's text is not a JSON primitive");
    JsObject* raw = jsObjectCreate(heap, nullptr, JsObjectClass_RawJson);
    jsDefineOwn(heap, raw, keyOfText(heap, "rawJSON"), jsCellValue(string), JsPropertyFlag_Enumerable);
    raw->extensible = false;
    call->result = jsCellValue(raw);
    return true;
}

// JSON.isRawJSON (https://tc39.es/proposal-json-parse-with-source/#sec-json.israwjson).
bool jsonIsRawJson(JsCallInfo* call) {
    JsObject* object = jsObjectOf(jsArg(call, 0));
    call->result = jsBool(object != nullptr && object->objectClass == JsObjectClass_RawJson);
    return true;
}

// What a stringify carries: its writer, the replacer, the keys it is limited to, and the objects that it is inside.
struct Stringify {
    JsRealm* realm;
    PrJsonWriter* writer;
    PrJsValue replacer;                 // a function, or undefined
    JsObject* PR_NULLABLE keys;         // an array of the keys of a replacer's list, or null
    RawArray<JsObject*> stack;
};

// Writes stringify's text as a string, or throws a RangeError if it is longer than the longest string.
bool textOut(JsRealm* realm, PrStringView text, PrJsValue* out) {
    JsString* string = jsStringFromTextWithin(realm, text);
    if (string == nullptr)
        return false;
    *out = jsCellValue(string);
    return true;
}

// The most bytes that stringify's text may reach as it writes, past which no string could hold it: three for each unit
// of the longest string, which keeps the writer's text in 32 bits.
constexpr size_t kMaxTextBytes = size_t(kJsMaxStringLength) * 3;

// The bytes of a string's JSON (ecma262/#sec-quotejsonstring): its quotes, two for a quote or a backslash or a control
// character with a short escape, six for any other control character, and six for a lone surrogate, whose WTF-8 takes
// three.
size_t quotedSize(PrStringView text) {
    size_t size = text.size + 2;
    for (size_t i = 0; i < text.size; ++i) {
        uint8_t byte = uint8_t(text.data[i]);
        if (byte == '"' || byte == '\\' || byte == '\b' || byte == '\f' || byte == '\n' || byte == '\r' || byte == '\t')
            size += 1;
        else if (byte < 0x20)
            size += 5;
        else if (byte == 0xed && i + 1 < text.size && uint8_t(text.data[i + 1]) >= 0xa0)
            size += 3;
    }
    return size;
}

// Throws a RangeError if writing `more` bytes would take the text past kMaxTextBytes.
bool roomFor(Stringify* s, size_t more) {
    if (prJsonWriterText(s->writer).size + more <= kMaxTextBytes)
        return true;
    return jsThrow(s->realm, PrJsErrorKind_RangeError, "the JSON text is too long");
}

// Returns true if a value that stringify reached is written: anything but undefined, a symbol and a function
// (SerializeJSONProperty, ecma262/#sec-serializejsonproperty).
bool serializable(PrJsValue value) {
    if (jsIsUndefined(value) || jsSymbolOf(value) != nullptr)
        return false;
    JsObject* object = jsObjectOf(value);
    return object == nullptr || !jsIsCallable(object);
}

// SerializeJSONProperty's (ecma262/#sec-serializejsonproperty) first steps: the value of `key` of `holder`, after its
// toJSON, which a BigInt finds on its prototype too, the replacer, and the unwrapping of a Number, String, Boolean or
// BigInt object.
bool resolve(Stringify* s, PrJsValue holder, JsKey key, PrJsValue* out) {
    JsRealm* realm = s->realm;
    JsHeap* heap = realm->heap;
    PrJsValue value = kJsUndefined;
    if (!jsGet(realm, holder, key, &value))
        return false;
    if (jsObjectOf(value) != nullptr || jsIsBigInt(value)) {
        PrJsValue toJson = kJsUndefined;
        if (!jsGetNamed(realm, value, "toJSON", &toJson))
            return false;
        JsObject* function = jsObjectOf(toJson);
        if (function != nullptr && jsIsCallable(function)) {
            PrJsValue name = jsKeyValue(heap, key);
            if (!jsCall(realm, toJson, value, &name, 1, &value))
                return false;
        }
    }
    if (!jsIsUndefined(s->replacer)) {
        PrJsValue args[2] = {jsKeyValue(heap, key), value};
        if (!jsCall(realm, s->replacer, holder, args, 2, &value))
            return false;
    }
    if (JsObject* object = jsObjectOf(value)) {
        if (object->objectClass == JsObjectClass_Number) {
            double number = 0;
            if (!jsToNumber(realm, value, &number))
                return false;
            value = jsNumber(number);
        } else if (object->objectClass == JsObjectClass_String) {
            JsString* string = nullptr;
            if (!jsToString(realm, value, &string))
                return false;
            value = jsCellValue(string);
        } else if (object->objectClass == JsObjectClass_Boolean || object->objectClass == JsObjectClass_BigInt) {
            value = jsAs<JsInternalObject>(object)->primitive;
        }
    }
    *out = value;
    return true;
}

bool write(Stringify* s, PrJsValue value);

// SerializeJSONObject (ecma262/#sec-serializejsonobject): writes an object's members, those whose values are
// serializable, by the replacer's keys or its own enumerable keys, which an ordinary object's storage lists and any
// other object's [[OwnPropertyKeys]] and [[GetOwnProperty]] give (EnumerableOwnProperties).
bool writeObject(Stringify* s, JsObject* object) {
    JsRealm* realm = s->realm;
    RawArray<JsKey> keys{};
    bool ok = true;
    if (s->keys != nullptr) {
        for (uint32_t i = 0; i < jsAs<JsArrayObject>(s->keys)->elements.count; ++i)
            keys.push(jsKeyOf(realm->heap, jsStringOf(jsAs<JsArrayObject>(s->keys)->elements.data[i])));
    } else if (object->objectClass == JsObjectClass_Plain) {
        jsOwnKeys(realm->heap, object, JsKeyFilter_Strings | JsKeyFilter_Enumerable, &keys);
    } else {
        ok = jsOwnKeysFiltered(realm, object, JsKeyFilter_Strings | JsKeyFilter_Enumerable, &keys);
    }
    if (!ok) {
        keys.reset();
        return false;
    }
    prJsonWriterBeginObject(s->writer);
    for (uint32_t i = 0; i < keys.count && ok; ++i) {
        PrJsValue value = kJsUndefined;
        ok = jsCheckInterrupt(realm) && resolve(s, jsCellValue(object), keys.data[i], &value);
        if (!ok || !serializable(value))
            continue;
        PrRawString name = jsKeyText(realm->heap, keys.data[i]);
        ok = roomFor(s, quotedSize(prRawStringView(&name)) + 1);
        if (ok)
            prJsonWriterKey(s->writer, prRawStringView(&name));
        prRawStringReset(&name);
        ok = ok && write(s, value);
    }
    keys.reset();
    // A write that fails leaves the writer as it is, since the stringify discards it.
    if (ok)
        prJsonWriterEndObject(s->writer);
    return ok;
}

// SerializeJSONArray (ecma262/#sec-serializejsonarray): writes the elements up to the array's length, an unserializable
// one as null.
bool writeArray(Stringify* s, JsObject* array) {
    uint64_t length = 0;
    if (!jsLengthOfArrayLike(s->realm, array, &length))
        return false;
    prJsonWriterBeginArray(s->writer);
    bool ok = true;
    for (uint64_t i = 0; i < length && ok; ++i) {
        PrJsValue value = kJsUndefined;
        ok = jsCheckInterrupt(s->realm) && resolve(s, jsCellValue(array), jsKeyOfIndex(s->realm->heap, i), &value);
        if (ok && !serializable(value)) {
            ok = roomFor(s, 5);
            if (ok)
                prJsonWriterNull(s->writer);
        }
        else if (ok)
            ok = write(s, value);
    }
    if (ok)
        prJsonWriterEndArray(s->writer);
    return ok;
}

// Writes a resolved, serializable value, as SerializeJSONProperty (ecma262/#sec-serializejsonproperty) does. Nested
// objects and arrays recurse, as deep as the native stack holds.
bool write(Stringify* s, PrJsValue value) {
    return jsStackLevel(s->realm, [&] {
        // Room for any value but a string, with the separator and the indentation of a line before it.
        if (!roomFor(s, 64 + 11 * size_t(s->stack.count)))
            return false;
        if (jsIsNull(value)) {
            prJsonWriterNull(s->writer);
            return true;
        }
        if (jsIsBool(value)) {
            prJsonWriterBool(s->writer, value.bits == kJsTrueBits);
            return true;
        }
        if (jsIsNumber(value)) {
            prJsonWriterNumber(s->writer, jsNumberOf(value));
            return true;
        }
        if (const JsString* string = jsStringOf(value)) {
            PrStringView text = jsStringView(string);
            if (!roomFor(s, quotedSize(text)))
                return false;
            prJsonWriterString(s->writer, text);
            return true;
        }
        if (jsIsBigInt(value))
            return jsThrow(s->realm, PrJsErrorKind_TypeError, "JSON.stringify cannot write a BigInt");
        JsObject* object = jsObjectOf(value);
        // A raw JSON object is its text, which it keeps frozen.
        if (object->objectClass == JsObjectClass_RawJson) {
            JsProperty raw = jsFindOwn(s->realm->heap, object, keyOfText(s->realm->heap, "rawJSON"));
            if (!roomFor(s, jsStringView(jsStringOf(*raw.value)).size + 1))
                return false;
            prJsonWriterRaw(s->writer, jsStringView(jsStringOf(*raw.value)));
            return true;
        }
        for (uint32_t i = 0; i < s->stack.count; ++i) {
            if (s->stack.data[i] == object)
                return jsThrow(s->realm, PrJsErrorKind_TypeError, "JSON.stringify cannot write a cyclic structure");
        }
        bool isArray = false;
        if (!jsIsArray(s->realm, value, &isArray))
            return false;
        s->stack.push(object);
        bool ok = isArray ? writeArray(s, object) : writeObject(s, object);
        s->stack.pop();
        return ok;
    });
}

// The keys of a replacer's list, which JSON.stringify (ecma262/#sec-json.stringify) reads, each once, in the order the
// list gives them: strings, numbers, and their objects.
bool replacerKeys(JsRealm* realm, JsObject* list, JsObject** out) {
    JsObject* keys = jsArrayCreate(realm->heap, realm, 0);
    jsScopeKeep(realm->heap, jsCellValue(keys));
    uint64_t length = 0;
    if (!jsLengthOfArrayLike(realm, list, &length))
        return false;
    // The keys taken, by their table keys, so that a repeat is found at once however long the list.
    JsHashTable taken{};
    for (uint64_t i = 0; i < length; ++i) {
        PrJsValue item = kJsUndefined;
        if (!jsCheckInterrupt(realm) || !jsGet(realm, jsCellValue(list), jsKeyIndex(uint32_t(i)), &item)) {
            taken.reset();
            return false;
        }
        JsObject* wrapper = jsObjectOf(item);
        bool usable = jsStringOf(item) != nullptr || jsIsNumber(item) ||
            (wrapper != nullptr && (wrapper->objectClass == JsObjectClass_String ||
                wrapper->objectClass == JsObjectClass_Number));
        if (!usable)
            continue;
        JsString* key = nullptr;
        if (!jsToString(realm, item, &key)) {
            taken.reset();
            return false;
        }
        uint32_t* seen = taken.findOrInsert(jsKeyTableKey(jsKeyOf(realm->heap, key)), 0);
        if (*seen == 0) {
            *seen = 1;
            jsArrayPush(keys, jsCellValue(key));
        }
    }
    taken.reset();
    *out = keys;
    return true;
}

// The indent that stringify's space argument asks for: up to ten spaces, or the first ten code units of a string.
bool indentOf(JsRealm* realm, PrJsValue space, PrRawString* out) {
    if (JsObject* object = jsObjectOf(space)) {
        if (object->objectClass == JsObjectClass_Number) {
            double number = 0;
            if (!jsToNumber(realm, space, &number))
                return false;
            space = jsNumber(number);
        } else if (object->objectClass == JsObjectClass_String) {
            JsString* string = nullptr;
            if (!jsToString(realm, space, &string))
                return false;
            space = jsCellValue(string);
        }
    }
    if (jsIsNumber(space)) {
        double count = jsToIntegerOrInfinity(jsNumberOf(space));
        for (double i = 0; i < count && i < 10; ++i)
            prRawStringAppend(out, " ");
    } else if (const JsString* string = jsStringOf(space)) {
        uint32_t length = string->length < 10 ? string->length : 10;
        prRawStringAppend(out, jsStringView(jsStringSlice(realm->heap, string, 0, length)));
    }
    return true;
}

// SerializeJSONProperty of `value` as JSON.stringify (ecma262/#sec-json.stringify) serializes it, with `replacer` and
// `space`: writes the text, or undefined for a value that has none.
bool stringify(JsRealm* realm, PrJsValue input, PrJsValue replacer, PrJsValue space, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    Stringify s = {.realm = realm, .writer = nullptr};
    if (JsObject* object = jsObjectOf(replacer)) {
        bool isArray = false;
        if (jsIsCallable(object))
            s.replacer = replacer;
        else if (!jsIsArray(realm, replacer, &isArray) || (isArray && !replacerKeys(realm, object, &s.keys)))
            return false;
    }
    PrRawString indent = prRawStringEmpty();
    if (!indentOf(realm, space, &indent))
        return false;
    // The value is the member "" of a holder, which the replacer sees as its first receiver.
    JsObject* holder = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    JsKey empty = keyOfText(heap, "");
    jsDefineOwn(heap, holder, empty, input, JsPropertyFlag_Default);
    PrJsValue value = kJsUndefined;
    bool ok = resolve(&s, jsCellValue(holder), empty, &value);
    *out = kJsUndefined;
    if (ok && serializable(value)) {
        s.writer = prJsonWriterCreate();
        prJsonWriterSetIndent(s.writer, prRawStringView(&indent));
        ok = write(&s, value);
        if (ok)
            ok = textOut(realm, prJsonWriterText(s.writer), out);
        prJsonWriterDestroy(s.writer);
    }
    s.stack.reset();
    prRawStringReset(&indent);
    return ok;
}

// JSON.stringify (ecma262/#sec-json.stringify).
bool jsonStringify(JsCallInfo* call) {
    return stringify(call->realm, jsArg(call, 0), jsArg(call, 1), jsArg(call, 2), &call->result);
}

} // namespace

void jsJsonInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsObject* json = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    jsDefineNamed(realm, realm->global, "JSON", jsCellValue(json), JsPropertyFlag_Hidden);
    // JSON[%Symbol.toStringTag%] (ecma262/#sec-json-%symbol.tostringtag%).
    jsDefineOwn(heap, json, jsWellKnownKey(heap, JsWellKnown_ToStringTag), jsCellValue(jsStringFromText(heap, "JSON")),
        JsPropertyFlag_Configurable);
    jsDefineNamed(realm, json, "parse", jsCellValue(jsNativeCreate(realm, "parse", 2, jsonParse)),
        JsPropertyFlag_Hidden);
    jsDefineNamed(realm, json, "stringify", jsCellValue(jsNativeCreate(realm, "stringify", 3, jsonStringify)),
        JsPropertyFlag_Hidden);
    jsDefineNamed(realm, json, "rawJSON", jsCellValue(jsNativeCreate(realm, "rawJSON", 1, jsonRawJson)),
        JsPropertyFlag_Hidden);
    jsDefineNamed(realm, json, "isRawJSON", jsCellValue(jsNativeCreate(realm, "isRawJSON", 1, jsonIsRawJson)),
        JsPropertyFlag_Hidden);
}

bool jsJsonParse(JsRealm* realm, PrStringView text, PrJsValue* out) {
    PrJson* document = prJsonCreate();
    size_t errorAt = 0;
    bool parsed = prJsonParseWtf8(document, text, UINT32_MAX, &errorAt);
    // Text of any depth parses, and making its values may run out of native stack, which throws a RangeError.
    bool ok = parsed && valueOf(realm, document, 0, nullptr, out);
    prJsonDestroy(document);
    return parsed ? ok : jsThrow(realm, PrJsErrorKind_SyntaxError, "JSON.parse found text that is not JSON");
}

bool jsJsonStringify(JsRealm* realm, PrJsValue value, PrJsValue* out) {
    return stringify(realm, value, kJsUndefined, kJsUndefined, out);
}

} // namespace pr_impl
