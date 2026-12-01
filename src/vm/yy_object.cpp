#include "vm/yy_object.h"

#include <algorithm>
#include <utility>

namespace gms {

// ---------------------------------------------------------------------------
// YYObjectBase
// ---------------------------------------------------------------------------

YYObjectBase::YYObjectBase(ObjectKind kind, GcHeap* heap, bool pinned) noexcept
    : kind_(kind), heap_(heap), pinned_(pinned) {}

YYObjectBase::~YYObjectBase() {
    clear_references();
}

void YYObjectBase::release() noexcept {
    if (ref_count_ > 0u) {
        --ref_count_;
    }
    if (ref_count_ == 0u && !pinned_ && !gc_releasing) {
        gc_releasing = true;
        if (heap_ != nullptr) {
            heap_->untrack_object(this);
        }
        clear_references();
        delete this;
    }
}

void YYObjectBase::set_prototype(YYObjectBase* proto) noexcept {
    if (prototype_ == proto) {
        return;
    }
    if (proto != nullptr) {
        proto->add_ref();
    }
    YYObjectBase* old = prototype_;
    prototype_ = proto;
    if (old != nullptr) {
        old->release();
    }
}

bool YYObjectBase::has_own_var(std::string_view name) const {
    return vars_.find(std::string(name)) != vars_.end();
}

bool YYObjectBase::has_var(std::string_view name) const {
    const std::string key(name);
    const YYObjectBase* cur = this;
    int depth = 0;
    while (cur != nullptr && depth < 32) {
        if (cur->vars_.find(key) != cur->vars_.end()) {
            return true;
        }
        cur = cur->prototype_;
        ++depth;
    }
    return false;
}

const RValue* YYObjectBase::find_own_var(std::string_view name) const {
    const auto it = vars_.find(std::string(name));
    return (it != vars_.end()) ? &it->second : nullptr;
}

const RValue* YYObjectBase::find_var(std::string_view name) const {
    const std::string key(name);
    const YYObjectBase* cur = this;
    int depth = 0;
    while (cur != nullptr && depth < 32) {
        const auto it = cur->vars_.find(key);
        if (it != cur->vars_.end()) {
            return &it->second;
        }
        cur = cur->prototype_;
        ++depth;
    }
    return nullptr;
}

RValue* YYObjectBase::find_own_var_mut(std::string_view name) {
    const auto it = vars_.find(std::string(name));
    return (it != vars_.end()) ? &it->second : nullptr;
}

RValue& YYObjectBase::get_or_create_var(std::string_view name) {
    std::string key(name);
    const auto it = vars_.find(key);
    if (it != vars_.end()) {
        return it->second;
    }
    var_order_.push_back(key);
    auto [inserted, _] = vars_.emplace(std::move(key), RValue::make_undefined());
    return inserted->second;
}

void YYObjectBase::set_var(std::string_view name, RValue value) {
    std::string key(name);
    const auto it = vars_.find(key);
    if (it != vars_.end()) {
        it->second = std::move(value);
        return;
    }
    var_order_.push_back(key);
    vars_.emplace(std::move(key), std::move(value));
}

bool YYObjectBase::remove_var(std::string_view name) {
    const std::string key(name);
    const auto it = vars_.find(key);
    if (it == vars_.end()) {
        return false;
    }
    vars_.erase(it);
    const auto oit = std::find(var_order_.begin(), var_order_.end(), key);
    if (oit != var_order_.end()) {
        var_order_.erase(oit);
    }
    return true;
}

void YYObjectBase::trace_references(
    std::vector<YYObjectBase*>& obj_worklist,
    std::vector<RefArray*>& arr_worklist) const {
    if (prototype_ != nullptr && !prototype_->gc_marked) {
        prototype_->gc_marked = true;
        obj_worklist.push_back(prototype_);
    }
    for (const auto& [_, val] : vars_) {
        if ((val.kind == ValueKind::Object || val.kind == ValueKind::Method) &&
            val.v.obj != nullptr && !val.v.obj->gc_marked) {
            val.v.obj->gc_marked = true;
            obj_worklist.push_back(val.v.obj);
        } else if (val.kind == ValueKind::Array &&
                   val.v.arr != nullptr && !val.v.arr->gc_marked) {
            val.v.arr->gc_marked = true;
            arr_worklist.push_back(val.v.arr);
        }
    }
}

void YYObjectBase::clear_references() noexcept {
    if (prototype_ != nullptr) {
        YYObjectBase* p = prototype_;
        prototype_ = nullptr;
        p->release();
    }
    vars_.clear();
    var_order_.clear();
}

// ---------------------------------------------------------------------------
// MethodObject
// ---------------------------------------------------------------------------

MethodObject::~MethodObject() {
    clear_references();
}

void MethodObject::set_bound_self(YYObjectBase* self_obj) noexcept {
    if (bound_self_ == self_obj) {
        return;
    }
    if (self_obj != nullptr) {
        self_obj->add_ref();
    }
    YYObjectBase* old = bound_self_;
    bound_self_ = self_obj;
    if (old != nullptr) {
        old->release();
    }
}

void MethodObject::trace_references(
    std::vector<YYObjectBase*>& obj_worklist,
    std::vector<RefArray*>& arr_worklist) const {
    YYObjectBase::trace_references(obj_worklist, arr_worklist);
    if (bound_self_ != nullptr && !bound_self_->gc_marked) {
        bound_self_->gc_marked = true;
        obj_worklist.push_back(bound_self_);
    }
}

void MethodObject::clear_references() noexcept {
    if (bound_self_ != nullptr) {
        YYObjectBase* old = bound_self_;
        bound_self_ = nullptr;
        old->release();
    }
    YYObjectBase::clear_references();
}

// ---------------------------------------------------------------------------
// GcHeap
// ---------------------------------------------------------------------------

GcHeap::~GcHeap() {
    shutting_down_ = true;
    // Break all reference cycles before deleting tracked heap nodes.
    for (YYObjectBase* obj : objects_) {
        obj->gc_releasing = true;
    }
    for (RefArray* arr : arrays_) {
        arr->gc_releasing = true;
    }
    for (YYObjectBase* obj : objects_) {
        obj->clear_references();
    }
    for (RefArray* arr : arrays_) {
        arr->elements.clear();
    }
    for (YYObjectBase* obj : objects_) {
        delete obj;
    }
    for (RefArray* arr : arrays_) {
        delete arr;
    }
    objects_.clear();
    arrays_.clear();
}

void GcHeap::track_object(YYObjectBase* obj) {
    obj->gc_index = objects_.size();
    objects_.push_back(obj);
    ++allocs_since_gc_;
}

void GcHeap::track_array(RefArray* arr) {
    arr->gc_index = arrays_.size();
    arrays_.push_back(arr);
    ++allocs_since_gc_;
}

void GcHeap::untrack_object(YYObjectBase* obj) noexcept {
    if (shutting_down_ || obj == nullptr || obj->gc_index >= objects_.size()) {
        return;
    }
    const std::size_t idx = obj->gc_index;
    YYObjectBase* last = objects_.back();
    objects_[idx] = last;
    last->gc_index = idx;
    objects_.pop_back();
    obj->gc_index = static_cast<std::size_t>(-1);
}

void GcHeap::untrack_array(RefArray* arr) noexcept {
    if (shutting_down_ || arr == nullptr || arr->gc_index >= arrays_.size()) {
        return;
    }
    const std::size_t idx = arr->gc_index;
    RefArray* last = arrays_.back();
    arrays_[idx] = last;
    last->gc_index = idx;
    arrays_.pop_back();
    arr->gc_index = static_cast<std::size_t>(-1);
}

StructObject* GcHeap::alloc_struct() {
    auto* obj = new StructObject(this);
    track_object(obj);
    return obj;
}

InstanceObject* GcHeap::alloc_instance() {
    auto* obj = new InstanceObject(this);
    track_object(obj);
    obj->set_pinned(false);
    return obj;
}

MethodObject* GcHeap::alloc_method() {
    auto* obj = new MethodObject(this);
    track_object(obj);
    return obj;
}

StaticObject* GcHeap::alloc_static() {
    auto* obj = new StaticObject(this);
    track_object(obj);
    return obj;
}

RefArray* GcHeap::alloc_array(std::size_t initial_size, std::int64_t owner_id) {
    auto* arr = new RefArray();
    arr->heap = this;
    arr->owner_id = owner_id;
    if (initial_size > 0u) {
        arr->resize(initial_size);
    }
    track_array(arr);
    return arr;
}

RefArray* GcHeap::clone_array(const RefArray& src, std::int64_t new_owner_id) {
    auto* dst = alloc_array(0u, new_owner_id);
    dst->elements = src.elements;
    return dst;
}

std::size_t GcHeap::collect_cycles(const GcRoots& roots) {
    allocs_since_gc_ = 0u;

    for (YYObjectBase* obj : objects_) {
        obj->gc_marked = false;
    }
    for (RefArray* arr : arrays_) {
        arr->gc_marked = false;
    }
    // The global scope and other caller-owned roots can live outside the heap.
    for (YYObjectBase* root : roots.objects) {
        if (root != nullptr) root->gc_marked = false;
    }

    std::vector<YYObjectBase*> obj_worklist;
    std::vector<RefArray*> arr_worklist;
    obj_worklist.reserve(roots.objects.size() + 32u);
    arr_worklist.reserve(32u);

    auto mark_obj = [&](YYObjectBase* obj) {
        if (obj != nullptr && !obj->gc_marked) {
            obj->gc_marked = true;
            obj_worklist.push_back(obj);
        }
    };
    auto mark_val = [&](const RValue* rv) {
        if (rv == nullptr) return;
        if ((rv->kind == ValueKind::Object || rv->kind == ValueKind::Method) && rv->v.obj != nullptr) {
            mark_obj(rv->v.obj);
        } else if (rv->kind == ValueKind::Array && rv->v.arr != nullptr && !rv->v.arr->gc_marked) {
            rv->v.arr->gc_marked = true;
            arr_worklist.push_back(rv->v.arr);
        }
    };

    for (YYObjectBase* obj : objects_) {
        if (obj->is_pinned()) {
            mark_obj(obj);
        }
    }
    for (YYObjectBase* r : roots.objects) {
        mark_obj(r);
    }
    for (const RValue* rv : roots.values) {
        mark_val(rv);
    }

    while (!obj_worklist.empty() || !arr_worklist.empty()) {
        while (!obj_worklist.empty()) {
            YYObjectBase* obj = obj_worklist.back();
            obj_worklist.pop_back();
            obj->trace_references(obj_worklist, arr_worklist);
        }
        while (!arr_worklist.empty()) {
            RefArray* arr = arr_worklist.back();
            arr_worklist.pop_back();
            for (const RValue& elem : arr->elements) {
                mark_val(&elem);
            }
        }
    }

    // Collect unmarked (cyclic) objects and arrays.
    std::vector<YYObjectBase*> dead_objs;
    for (YYObjectBase* obj : objects_) {
        if (!obj->gc_marked && !obj->is_pinned()) {
            obj->gc_releasing = true;
            dead_objs.push_back(obj);
        }
    }
    std::vector<RefArray*> dead_arrs;
    for (RefArray* arr : arrays_) {
        if (!arr->gc_marked) {
            arr->gc_releasing = true;
            dead_arrs.push_back(arr);
        }
    }

    for (YYObjectBase* obj : dead_objs) {
        untrack_object(obj);
    }
    for (RefArray* arr : dead_arrs) {
        untrack_array(arr);
    }
    for (YYObjectBase* obj : dead_objs) {
        obj->clear_references();
    }
    for (RefArray* arr : dead_arrs) {
        arr->elements.clear();
    }
    for (YYObjectBase* obj : dead_objs) {
        delete obj;
    }
    for (RefArray* arr : dead_arrs) {
        delete arr;
    }

    return dead_objs.size() + dead_arrs.size();
}

} // namespace gms
