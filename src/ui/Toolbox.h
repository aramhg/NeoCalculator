#pragma once
#include "lvgl.h"
#include "input/KeyCodes.h"
#include "math/ToolboxCatalog.h"
#include "math/CursorController.h"

namespace ui::toolbox {
struct Receiver {
    void* owner=nullptr;
    vpam::CursorController* cursor=nullptr;
    uint8_t capabilities=0;
    // Called only after publication; lifetime ends with closeOwner in app end().
    void (*committed)(void*)=nullptr;
    vpam::MathStyle style=vpam::MathStyle::DISPLAY_STYLE;
    // Output-target mode reuses navigation/search/previews without insertion or
    // MRU updates. Both callbacks must validate the immutable identity.
    bool (*filter)(void*,const numos::toolbox::Entry&)=nullptr;
    bool (*selected)(void*,numos::toolbox::Identity)=nullptr;
    uint16_t initialGroup=0;
    // Only for filters invariant across every offered prefix of a unit item.
    bool filterUnitFamilies=false;
};
bool open(lv_obj_t* parent, Receiver receiver);
// A key that stands for one toolbox entry. While set, open() inserts the entry
// into the receiver's formula and shows no window. A call (a function of
// MathInputCalls.h) takes the operand before the cursor as first argument.
struct DirectInsert {
    numos::toolbox::Identity entry{};
    const char* call=nullptr;
};
void insertNext(DirectInsert);
const DirectInsert& directInsert();
inline bool directInsertPending() {return directInsert().entry.id || directInsert().call;}
bool active();
bool searching();
bool handle(const KeyEvent&);  // true means exclusively consumed, including releases
bool text(const char* utf8);  // SDL text, routed only while query has focus
bool back();
void closeOwner(void*);
#ifdef NATIVE_SIM
struct Snapshot {
    bool open=false, queryFocus=false;
    unsigned group=0,selection=0,top=0,count=0,id=0,variant=0,queryBytes=0,favorites=0,recent=0;
};
Snapshot snapshot();
bool debug(const char* expectation); // read-only product test observation
#endif
}
