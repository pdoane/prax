#include "pr/alloc.h"
#include "pr/array.h"
#include "pr/string.h"
#include "pr/undo.h"

#include "tools/harness/test.h"

extern "C" int prTestUndoCApi(void);

namespace pr_impl {

using namespace pr;

namespace {

// The model of the tests: a list of numbers, and what each action did to it.
struct Model {
    Array<int> values;
    uint32_t freed = 0;
    PrUndoHistory* history = nullptr;
};

// An action that appended `value`, or several values that typing merged.
struct Append {
    Model* model;
    Array<int> values;
};

// An action that set the value at `index` from `before` to `after`.
struct Set {
    Model* model;
    uint32_t index;
    int before;
    int after;
};

const PrUndoActionType kAppend = {
    .apply = [](void* state, PrUndoDirection direction, void* PR_NULLABLE) {
        Append& a = *static_cast<Append*>(state);
        if (direction == PrUndoDirection_Undo) {
            for (uint32_t i = 0; i < a.values.count(); ++i)
                a.model->values.pop();
        } else {
            a.model->values.append(a.values.span());
        }
    },
    .merge = [](void* state, void* next) {
        static_cast<Append*>(state)->values.append(static_cast<Append*>(next)->values.span());
        return true;
    },
    .free = [](void* state) {
        Append* a = static_cast<Append*>(state);
        ++a->model->freed;
        destroy(a);
    },
};

const PrUndoActionType kSet = {
    .apply = [](void* state, PrUndoDirection direction, void* PR_NULLABLE target) {
        Set& s = *static_cast<Set*>(state);
        s.model->values[s.index] = direction == PrUndoDirection_Undo ? s.before : s.after;
        if (target != nullptr)
            ++*static_cast<uint32_t*>(target);
    },
    .free = [](void* state) {
        Set* s = static_cast<Set*>(state);
        ++s->model->freed;
        destroy(s);
    },
};

// Appends `value` and records it.
void append(Model& m, int value) {
    m.values.push(value);
    Append* action = create<Append>(Append{&m, Array<int>({value})});
    prUndoHistoryRecord(m.history, &kAppend, action);
}

// Sets the value at `index` and records it.
void set(Model& m, uint32_t index, int value) {
    Set* action = create<Set>(Set{&m, index, m.values[index], value});
    m.values[index] = value;
    prUndoHistoryRecord(m.history, &kSet, action);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("undo: the public header compiles as C") {
    CHECK(prTestUndoCApi() == 0);
}

TEST_CASE("undo: a transaction is one step, reverted last action first and applied again first action first") {
    Model m;
    m.history = prUndoHistoryCreate();
    m.values = Array<int>({1, 2});
    prUndoHistoryBegin(m.history, "edit.paste");
    set(m, 0, 10);
    set(m, 1, 20);
    set(m, 0, 30);
    prUndoHistoryEnd(m.history);
    CHECK(m.values == Array<int>({30, 20}));
    CHECK(prUndoHistoryUndoLabel(m.history) == "edit.paste");
    uint32_t applied = 0;
    REQUIRE(prUndoHistoryUndo(m.history, &applied));
    CHECK(m.values == Array<int>({1, 2}));
    CHECK(applied == 3);
    CHECK(!prUndoHistoryCanUndo(m.history));
    CHECK(prUndoHistoryRedoLabel(m.history) == "edit.paste");
    REQUIRE(prUndoHistoryRedo(m.history, nullptr));
    CHECK(m.values == Array<int>({30, 20}));
    CHECK(!prUndoHistoryRedo(m.history, nullptr));
    prUndoHistoryDestroy(m.history);
    CHECK(m.freed == 3);
}

TEST_CASE("undo: steps of their own merge, until a break, an undo or a transaction keeps them apart") {
    Model m;
    m.history = prUndoHistoryCreate();
    append(m, 1);
    append(m, 2);
    append(m, 3);
    CHECK(m.freed == 2);
    prUndoHistoryBreak(m.history);
    append(m, 4);
    prUndoHistoryBegin(m.history, "");
    append(m, 5);
    prUndoHistoryEnd(m.history);
    CHECK(m.values == Array<int>({1, 2, 3, 4, 5}));
    REQUIRE(prUndoHistoryUndo(m.history, nullptr));
    CHECK(m.values == Array<int>({1, 2, 3, 4}));
    REQUIRE(prUndoHistoryUndo(m.history, nullptr));
    CHECK(m.values == Array<int>({1, 2, 3}));
    REQUIRE(prUndoHistoryUndo(m.history, nullptr));
    CHECK(m.values.isEmpty());
    // A step that was redone takes no merge.
    REQUIRE(prUndoHistoryRedo(m.history, nullptr));
    append(m, 9);
    REQUIRE(prUndoHistoryUndo(m.history, nullptr));
    CHECK(m.values == Array<int>({1, 2, 3}));
    prUndoHistoryDestroy(m.history);
}

TEST_CASE("undo: recording drops the redo steps, and nested transactions make one step of the outermost") {
    Model m;
    m.history = prUndoHistoryCreate();
    m.values = Array<int>({0});
    set(m, 0, 1);
    REQUIRE(prUndoHistoryUndo(m.history, nullptr));
    CHECK(prUndoHistoryCanRedo(m.history));
    prUndoHistoryBegin(m.history, "outer");
    set(m, 0, 2);
    prUndoHistoryBegin(m.history, "inner");
    set(m, 0, 3);
    prUndoHistoryEnd(m.history);
    // A step cannot be undone while a transaction is open.
    CHECK(!prUndoHistoryUndo(m.history, nullptr));
    prUndoHistoryEnd(m.history);
    CHECK(!prUndoHistoryCanRedo(m.history));
    CHECK(prUndoHistoryUndoLabel(m.history) == "outer");
    REQUIRE(prUndoHistoryUndo(m.history, nullptr));
    CHECK(m.values[0] == 0);
    CHECK(!prUndoHistoryCanUndo(m.history));
    // A transaction that records nothing makes no step.
    prUndoHistoryBegin(m.history, "empty");
    prUndoHistoryEnd(m.history);
    CHECK(prUndoHistoryRedoLabel(m.history) == "outer");
    prUndoHistoryDestroy(m.history);
}

TEST_CASE("undo: what changes while an action applies is not recorded, and clearing frees every step") {
    Model m;
    m.history = prUndoHistoryCreate();
    // An action whose revert makes a change that the model would record.
    static const PrUndoActionType kEcho = {
        .apply = [](void* state, PrUndoDirection, void* PR_NULLABLE) {
            Model& model = *static_cast<Model*>(state);
            CHECK(prUndoHistoryApplying(model.history));
            append(model, 7);
        },
    };
    prUndoHistoryRecord(m.history, &kEcho, &m);
    REQUIRE(prUndoHistoryUndo(m.history, nullptr));
    CHECK(m.values == Array<int>({7}));
    CHECK(m.freed == 1);
    CHECK(!prUndoHistoryApplying(m.history));
    CHECK(prUndoHistoryCanRedo(m.history));
    prUndoHistoryClear(m.history);
    CHECK(!prUndoHistoryCanRedo(m.history));
    CHECK(prUndoHistoryUndoLabel(m.history) == "");
    prUndoHistoryDestroy(m.history);
}
