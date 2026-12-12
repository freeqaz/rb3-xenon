#define RB3_OBJPTR_INLINE_OWNER_CTOR 1
#define RB3_TU_OBJPTR_OWNER_CTOR_DEFER_OBJECT 1
#define RB3_OBJOWNERPTR_INLINE_OWNER_CTOR 1
#include "rndobj/Trans.h"
#include "Trans.h"
#include "rndobj/Cam.h"
#include "math/Color.h"
#include "math/Mtx.h"
#include "obj/Object.h"
#include "os/System.h"
#include "rndobj/TransAnim.h"
#include "rndobj/Utl.h"
#include "obj/Data.h"
#include "os/Debug.h"
#include "utl/BinStream.h"
#include "math/Rot.h"
#include "utl/TextStream.h"

#ifdef HX_NATIVE
Plane RndTransformable::sShadowPlane;
#endif

RndTransformable::RndTransformable()
    : mParent(this), mTarget(this), mConstraint(kConstraintNone), mPreserveScale(false),
      mDirty(true) {
    mLocalXfm.Reset();
    mWorldXfm.Reset();
#ifdef HX_NATIVE
    mWorldWriterTag = kWorldNeverWritten; // X18 diagnostic, see Trans.h
    mWorldPubCaller = nullptr;
#endif
}

RndTransformable::~RndTransformable() {
    if (mParent) {
        mParent->mChildren.remove(this);
    }
#ifdef HX_NATIVE
    if (ObjectDir::InDeleteObjects()) {
        // During ObjectDir cascading destruction, NullifyAllRefs (Phase 0)
        // may have cleared children's mParent ObjOwnerPtr to null.  When
        // sub-object destructors subsequently `delete` those children, the
        // children's ~RndTransformable() sees mParent==null and SKIPS
        // mParent->mChildren.remove(this), leaving dangling pointers in
        // our mChildren list.  Iterating mChildren here would access freed
        // memory.  Since we are being destroyed, simply clear the list.
        mChildren.clear();
        return;
    }
#endif
    FOREACH (it, mChildren) {
        (*it)->mParent = nullptr;
        (*it)->SetDirty();
    }
}

void RndTransformable::Replace(ObjRef *from, Hmx::Object *to) {
    // Retail (0x823F94E8) compares `from` against the pointee's Hmx::Object
    // SUBOBJECT, not its raw RndTransformable*. Object is a VIRTUAL BASE of
    // RndTransformable at +0xb8 (compiler layout, /d1reportSingleClassLayout),
    // so retail emits the null-checked vbptr/vbtable upcast
    //   r11 = mParent.mObject; if (r11) r11 += 4 + *(*(r11+4)+4);
    // before the compare. RefIs()'s X360 branch compares the RAW Ptr(), which
    // is 0xb8 bytes off for this class -- the "MI/vbase cases can
    // false-negative here" case its own comment admits. That is a behavioural
    // bug, not only a matching one, so the upcast is spelled out here.
#ifdef HX_NATIVE
    // The native ring passes the ObjRef member itself as `from` (obj/Object.h
    // RefIs), never the dying object, so the retail compare (fn_823F94E8+0x34,
    // `cmplw cr6,r11,r4`) never matched natively: SetTransParent (the bl at
    // +0x64) never ran: a ReplaceRefs walk dropped the ref with mParent still
    // aimed at the old parent, off its ring, and the child stayed in the old
    // parent's mChildren and out of the new one's (lane A24).
    if (RefIs(from, mParent)) {
#else
    if (reinterpret_cast<void *>(static_cast<Hmx::Object *>(mParent.Ptr()))
        == reinterpret_cast<void *>(from)) {
#endif
        SetTransParent(dynamic_cast<RndTransformable *>(to), false);
        return;
    }
    // Retail has exactly one `bl` besides __RTDynamicCast (SetTransParent):
    // there is NO else-arm. Hmx::Object::Replace is empty in the match build
    // (its whole body is #ifdef HX_NATIVE, Object.cpp:228) but, with no LTCG,
    // calling it would still emit a bl retail does not have. Kept for native,
    // where the base forwards to mSinks.
#ifdef HX_NATIVE
    Hmx::Object::Replace(from, to);
#endif
}

BEGIN_HANDLERS(RndTransformable)
    HANDLE(copy_local_to, OnCopyLocalTo)
    HANDLE(set_constraint, OnSetTransConstraint)
    HANDLE(set_local_rot, OnSetLocalRot)
    HANDLE(set_local_rot_index, OnSetLocalRotIndex)
    HANDLE(set_local_rot_mat, OnSetLocalRotMat)
    HANDLE(set_local_pos, OnSetLocalPos)
    HANDLE(set_local_pos_index, OnSetLocalPosIndex)
    HANDLE(get_local_rot, OnGetLocalRot)
    HANDLE(get_local_rot_index, OnGetLocalRotIndex)
    HANDLE(get_local_pos, OnGetLocalPos)
    HANDLE(get_local_pos_index, OnGetLocalPosIndex)
    HANDLE(set_local_scale, OnSetLocalScale)
    HANDLE(set_local_scale_index, OnSetLocalScaleIndex)
    HANDLE(get_local_scale, OnGetLocalScale)
    HANDLE(get_local_scale_index, OnGetLocalScaleIndex)
    HANDLE_ACTION(normalize_local, Normalize(mLocalXfm.m, mLocalXfm.m))
    HANDLE(get_world_forward, OnGetWorldForward)
    HANDLE(get_world_pos, OnGetWorldPos)
    HANDLE(get_world_rot, OnGetWorldRot)
    HANDLE_ACTION(
        set_trans_parent,
        SetTransParent(
            _msg->Obj<RndTransformable>(2),
            _msg->Size() > 3 ? (bool)(_msg->Int(3) != 0) : false
        )
    )
    HANDLE_EXPR(trans_parent, mParent.Ptr())
    HANDLE_ACTION(reset_xfm, DirtyLocalXfm().Reset())
    HANDLE_ACTION(
        distribute_children, DistributeChildren(_msg->Int(2) != 0, _msg->Float(3))
    )
    HANDLE(get_children, OnGetChildren)
    HANDLE_VIRTUAL_SUPERCLASS(Hmx::Object)
END_HANDLERS

BEGIN_PROPSYNCS(RndTransformable)
    SYNC_PROP_SET(
        trans_parent, mParent.Ptr(), SetTransParent(_val.Obj<RndTransformable>(), true)
    )
    SYNC_PROP_SET(
        trans_constraint,
        mConstraint,
        SetTransConstraint((Constraint)_val.Int(), mTarget, mPreserveScale)
    )
    SYNC_PROP_SET(
        trans_target,
        mTarget.Ptr(),
        SetTransConstraint(mConstraint, _val.Obj<RndTransformable>(), mPreserveScale)
    )
    SYNC_PROP_SET(
        preserve_scale,
        mPreserveScale,
        SetTransConstraint(mConstraint, mTarget, _val.Int())
    )
    /* Retail RB3's RndTransformable::SyncProperty (0x823F9680, 828 B) has
     * EXACTLY FOUR prop arms -- trans_parent / trans_constraint / trans_target /
     * preserve_scale -- and then falls straight through to `li r3,0`. Verified
     * from retail bytes: four static-Symbol guard blocks (lbl_82CC00A4 bit 0x1,
     * 82CC00A0 bit 0x2, 82CC009C bit 0x4, 82CC0098 bit 0x8) whose strings
     * resolve to exactly those four names. There is no local_xfm and no
     * world_xfm arm.
     *
     * DC3 has both arms here, but DC3 is NEWER than RB3 and a reference agreeing
     * with our source proves nothing -- retail is the arbiter. Their surplus is
     * what inflates our frame to 0xd0 against retail's `stwu r1,-0xb0(r1)`.
     *
     * Retail likewise has NO superclass sync here. SYNC_VIRTUAL_SUPERCLASS
     * (Object.h:1542) expands to
     *     if (ClassName() == StaticClassName()) if (Hmx::Object::SyncProperty(...)) return true;
     * which costs a virtual ClassName() dispatch + a Symbol compare + the
     * Object::SyncProperty call -- 28 instructions retail simply does not have.
     * It also needed two extra callee-saved regs (__savegprlr_24 vs retail's
     * __savegprlr_26) and two Symbol temporaries, which is the REAL source of
     * the +0x20 frame -- NOT the surplus props. END_PROPSYNCS already emits the
     * `return false` that retail falls through to at 0x823F99B0. */
END_PROPSYNCS

BEGIN_SAVES(RndTransformable)
    SAVE_REVS(9, 0)
    SAVE_VIRTUAL_SUPERCLASS(Hmx::Object)
    bs << mLocalXfm;
    bs << mWorldXfm;
    bs << mConstraint;
    bs << mTarget << mPreserveScale << mParent;
END_SAVES

BEGIN_COPYS(RndTransformable)
    COPY_VIRTUAL_SUPERCLASS(Hmx::Object)
    CREATE_COPY(RndTransformable)
    BEGIN_COPYING_MEMBERS
        const Transform &srcWorldXfm = c->mWorldXfm;
        mWorldXfm = srcWorldXfm;
#ifdef HX_NATIVE
        mWorldWriterTag = kWorldCopied; // X18
#endif
        const Transform &srcLocalXfm = c->mLocalXfm;
        mLocalXfm = srcLocalXfm;
        if (ty != kCopyFromMax) {
            COPY_MEMBER(mPreserveScale)
            COPY_MEMBER(mConstraint)
            COPY_MEMBER(mTarget)
        } else if (mConstraint == c->mConstraint) {
            COPY_MEMBER(mTarget)
        }
        SetTransParent(c->mParent, false);
    END_COPYING_MEMBERS
END_COPYS

INIT_REVS(9, 0)

#ifndef HX_NATIVE
// Retail (0x823FA038) splits the revision into a file-static {altRev, rev}
// pair and re-reads the halfword at every test (`lhz`/`cmplwi`); every field
// comes straight off `bs` -- no BinStreamRev on the stack.
static struct {
    __declspec(align(4)) unsigned short altRev;
    __declspec(align(4)) unsigned short rev;
} gRevs_Trans;
#define TRANS_LOAD_REV gRevs_Trans.rev
#define TRANS_LOAD_STREAM bs
#else
#define TRANS_LOAD_REV gRev
#define TRANS_LOAD_STREAM d
#endif
BEGIN_LOADS(RndTransformable)
#ifndef HX_NATIVE
    int rev;
    bs >> rev;
    gRevs_Trans.rev = getHmxRev(rev);
    gRevs_Trans.altRev = getAltRev(rev);
#else
    LOAD_REVS(bs)
    ASSERT_REVS(9, 0)
    int gRev = d.rev;
#endif
    if (ClassName() == StaticClassName()) {
        Hmx::Object::Load(bs);
    }
    if (gLoadingProxyFromDisk) {
        Transform t;
        bs >> t >> t;
    } else {
        bs >> mLocalXfm >> mWorldXfm;
#ifdef HX_NATIVE
        mWorldWriterTag = kWorldLoaded; // X18 -- world came straight off disk
#endif
    }
    if (TRANS_LOAD_REV < 9) {
        ObjPtrList<RndTransformable> l(this);
        bs >> l;
        FOREACH (it, l) {
            (*it)->SetTransParent(this, false);
        }
    }

    // An if/else ladder, not a switch: retail (0x823FA038) tests the rev with
    // an unsigned compare chain (> 8, > 6, == 6, >= 3, != 0).
    if (TRANS_LOAD_REV > 8) {
        bs >> (int &)mConstraint;
    } else if (TRANS_LOAD_REV > 6) {
        bs >> (int &)mConstraint;
        if (mConstraint == 4) {
            mConstraint = kConstraintNone;
        } else if (mConstraint > 1 && mConstraint < 5) {
            mConstraint = (Constraint)(mConstraint + kConstraintLocalRotate);
        }
    } else if (TRANS_LOAD_REV == 6) {
        bs >> (int &)mConstraint;
        mPreserveScale = mConstraint > kConstraintTargetWorld;
        if (mConstraint > 9) {
            mConstraint = (Constraint)(mConstraint - kConstraintBillboardZ);
        } else if (mConstraint > 2) {
            mConstraint = (Constraint)(mConstraint - kConstraintLocalRotate);
        } else if (mConstraint == 2) {
            mConstraint = kConstraintParentWorld;
        }
    } else if (TRANS_LOAD_REV >= 3) {
        // Rev 3-5 packed the constraint mode and the preserve-scale flag into one
        // int: bit 0x80 is preserve-scale, the low bits select the billboard mode
        // (hence the 0x04/0x84, 0x08/0x88, ... case pairs below).
        int packedConstraint;
        bs >> packedConstraint;
        mPreserveScale = (packedConstraint & 0x80) != 0;

        switch (packedConstraint) {
        case 0x4:
        case 0x84:
            mConstraint = kConstraintBillboardZ;
            break;
        case 0x8:
        case 0x88:
            mConstraint = kConstraintBillboardXZ;
            break;
        case 0x10:
        case 0x90:
            mConstraint = kConstraintBillboardXYZ;
            break;
        case 0x20:
        case 0xA0:
            mConstraint = kConstraintFastBillboardXYZ;
            break;
        case 0x40:
            mConstraint = kConstraintLocalRotate;
            break;
        default:
            mConstraint = kConstraintNone;
            break;
        }
    } else if (TRANS_LOAD_REV != 0) {
        unsigned int numb4;
        bs >> (int &)numb4;
        int sp80[6] = { 0, 0, 0, 5, 6, 7 };
        if (numb4 >= 0x18) {
            mConstraint = kConstraintNone;
        } else {
            mConstraint = (Constraint)sp80[numb4];
        }
    }
    if (TRANS_LOAD_REV > 0 && TRANS_LOAD_REV < 7) {
        Vector3 v;
        bs >> v;
        if (!v.IsZero()) {
            MILO_LOG("Transform origin no longer supported\n");
        }
    }
    if (TRANS_LOAD_REV > 1 && TRANS_LOAD_REV < 5) {
        bool b3u;
        TRANS_LOAD_STREAM >> b3u;
    }
    if (TRANS_LOAD_REV > 5 && TRANS_LOAD_REV < 8) {
        Sphere s;
        bs >> s;
        RndDrawable *draw = dynamic_cast<RndDrawable *>(this);
        if (draw)
            draw->SetSphere(s);
    }
    if (TRANS_LOAD_REV > 5) {
        if (gLoadingProxyFromDisk) {
            ObjPtr<RndTransformable> tPtr(this);
            tPtr.Load(bs, false, 0);
        } else
            bs >> mTarget;
    }
    if (TRANS_LOAD_REV > 6)
        TRANS_LOAD_STREAM >> mPreserveScale;
    if (TRANS_LOAD_REV > 8) {
        ObjPtr<RndTransformable> tPtr(this);
        if (!gLoadingProxyFromDisk) {
            bs >> tPtr;
            SetTransParent(tPtr, false);
        } else
            tPtr.Load(bs, false, 0);
    } else if (TRANS_LOAD_REV > 6) {
        ObjPtr<RndTransformable> tPtr(this);
        bs >> tPtr;
        if (tPtr != this) {
            SetTransParent(tPtr, false);
            mConstraint = kConstraintParentWorld;
        }
    } else if (TRANS_LOAD_REV == 6 && mConstraint == kConstraintParentWorld) {
        SetTransParent(mTarget, false);
    }
END_LOADS
#undef TRANS_LOAD_REV
#undef TRANS_LOAD_STREAM

void RndTransformable::Highlight() { UtilDrawAxes(WorldXfm(), 3, Hmx::Color(1, 1, 1)); }

__forceinline TextStream &operator<<(TextStream &ts, RndTransformable::Constraint c) {
    if (c == RndTransformable::kConstraintNone) {
        ts << "None";
    } else if (c == RndTransformable::kConstraintLocalRotate) {
        ts << "LocalRotate";
    } else if (c == RndTransformable::kConstraintLookAtTarget) {
        ts << "LookAtTarget";
    } else if (c == RndTransformable::kConstraintShadowTarget) {
        ts << "ShadowTarget";
    } else if (c == RndTransformable::kConstraintParentWorld) {
        ts << "ParentWorld";
    } else if (c == RndTransformable::kConstraintBillboardZ) {
        ts << "BillboardZ";
    } else if (c == RndTransformable::kConstraintBillboardXZ) {
        ts << "BillboardXZ";
    } else if (c == RndTransformable::kConstraintBillboardXYZ) {
        ts << "BillboardXYZ";
    } else if (c == RndTransformable::kConstraintFastBillboardXYZ) {
        ts << "FastBillboardXYZ";
    }
    return ts;
}

void RndTransformable::Print() {
    TheDebug << "   localXfm: " << mLocalXfm << "\n";
    TheDebug << "   worldXfm: " << mWorldXfm << "\n";
    TheDebug << "   constraint: " << mConstraint << "\n";
    TheDebug << "   preserveScale: " << mPreserveScale << "\n";
    TheDebug << "   parent: " << mParent << "\n";
}

void RndTransformable::GetLocalRot(Vector3 &v) const {
    Hmx::Matrix3 m;
    m = mLocalXfm.m;
    Normalize(m, m);
    MakeEuler(m, v);
    v *= RAD2DEG;
}

void RndTransformable::SetDirty_Force() {
    mDirty = true;
    if (!mChildren.empty()) {
        FOREACH (it, mChildren) {
            (*it)->SetDirty();
        }
    }
}

namespace {
    bool HorizontalCmp(const RndTransformable *t1, const RndTransformable *t2) {
        return t1->LocalXfm().v[0] < t2->LocalXfm().v[0];
    }

    bool VerticalCmp(const RndTransformable *t1, const RndTransformable *t2) {
        return t1->LocalXfm().v[2] > t2->LocalXfm().v[2];
    }
}

DataNode RndTransformable::OnGetLocalPos(const DataArray *da) {
    *da->Var(2) = mLocalXfm.v.x;
    *da->Var(3) = mLocalXfm.v.y;
    *da->Var(4) = mLocalXfm.v.z;
    return 0;
}

DataNode RndTransformable::OnGetLocalPosIndex(const DataArray *a) {
    MILO_ASSERT(a->Int(2) < 3, 0x351);
    return mLocalXfm.v[a->Int(2)];
}

DataNode RndTransformable::OnGetLocalRot(const DataArray *a) {
    // GetLocalRot's body, inline in retail (0x823F7ED0 calls Normalize and
    // MakeEuler directly).
    Hmx::Matrix3 m;
    m = mLocalXfm.m;
    Normalize(m, m);
    Vector3 v;
    MakeEuler(m, v);
    v *= RAD2DEG;
    *a->Var(2) = v.x;
    *a->Var(3) = v.y;
    *a->Var(4) = v.z;
    return 0;
}

DataNode RndTransformable::OnGetLocalRotIndex(const DataArray *a) {
    MILO_ASSERT(a->Int(2) < 3, 0x36B);
    Vector3 v1, v2;
    MakeEulerScale(mLocalXfm.m, v1, v2);
    v1 *= RAD2DEG;
    return v1[a->Int(2)];
}

DataNode RndTransformable::OnSetLocalScale(const DataArray *a) {
    SetLocalScale(this, Vector3(a->Float(2), a->Float(3), a->Float(4)));
    return 0;
}

DataNode RndTransformable::OnSetLocalScaleIndex(const DataArray *a) {
    MILO_ASSERT(a->Int(2) < 3, 0x3C1);
    Vector3 v28;
    MakeScale(LocalXfm().m, v28);
    v28[a->Int(2)] = a->Float(3);
    SetLocalScale(this, v28);
    return 0;
}

DataNode RndTransformable::OnGetLocalScale(const DataArray *da) {
    Vector3 v20;
    MakeScale(LocalXfm().m, v20);
    *da->Var(2) = v20.x;
    *da->Var(3) = v20.y;
    *da->Var(4) = v20.z;
    return 0;
}

DataNode RndTransformable::OnGetLocalScaleIndex(const DataArray *a) {
    MILO_ASSERT(a->Int(2) < 3, 0x3D9);
    Vector3 v28;
    MakeScale(LocalXfm().m, v28);
    return v28[a->Int(2)];
}

void RndTransformable::SetWorldXfm(const Transform &tf) {
    mWorldXfm = tf;
    mDirty = false;
#ifdef HX_NATIVE
    // X18: THE tag that matters. This is how IK and placement publish a world
    // directly; mDirty=false means WorldXfm() will hand this cached value back
    // forever, and `W == L*parentW` is NOT expected to hold for it.
    mWorldWriterTag = kWorldPublished;
#ifdef __EMSCRIPTEN__
    // rb3x-web: on wasm __builtin_return_address lowers to emscripten's JS
    // _emscripten_return_address, which builds and parses `new Error().stack`
    // on every call. SetWorldXfm runs thousands of times a frame (crowd,
    // characters, IK), and that stack walk over the JSPI stack was ~44% of the
    // renderer's CPU on the title screen (perf + --perf-basic-prof, 2026-12-12).
    // The caller is a native debugging aid only (main_render.cpp's dump).
    mWorldPubCaller = nullptr;
#else
    mWorldPubCaller = __builtin_return_address(0);
#endif
#endif
    UpdatedWorldXfm();
    FOREACH (it, mChildren) {
        (*it)->SetDirty();
    }
}

void RndTransformable::SetWorldPos(const Vector3 &pos) {
    mWorldXfm.v = pos;
#ifdef HX_NATIVE
    mWorldWriterTag = kWorldPublished; // X18; note this one does NOT clear mDirty
#endif
    UpdatedWorldXfm();
    FOREACH (it, mChildren) {
        (*it)->SetDirty();
    }
}

void RndTransformable::SetTransConstraint(
    Constraint cst, RndTransformable *t, bool preserveScale
) {
    MILO_ASSERT(t != this, 0x164);
    mConstraint = cst;
    mPreserveScale = preserveScale;
    mTarget = t;
    SetDirty();
}

DataNode RndTransformable::OnCopyLocalTo(const DataArray *da) {
    DataArray *arr;
    int i;
    arr = da->Array(2);
    for (i = arr->Size() - 1; i >= 0; i--) {
        RndTransformable *t = arr->Obj<RndTransformable>(i);
        t->SetLocalXfm(LocalXfm());
    }
    return 0;
}

DataNode RndTransformable::OnSetLocalPos(const DataArray *da) {
    SetLocalPos(Vector3(da->Float(2), da->Float(3), da->Float(4)));
    return 0;
}

DataNode RndTransformable::OnSetLocalPosIndex(const DataArray *a) {
    MILO_ASSERT(a->Int(2) < 3, 0x385);
    Vector3 v28(mLocalXfm.v);
    v28[a->Int(2)] = a->Float(3);
    SetLocalPos(v28);
    return 0;
}

void RndTransformable::SetLocalRot(Vector3 v) {
    v *= DEG2RAD;
    Hmx::Matrix3 m;
    MakeRotMatrix(v, m, true);
    SetLocalRot(m);
}

DataNode RndTransformable::OnSetLocalRot(const DataArray *da) {
    SetLocalRot(Vector3(da->Float(2), da->Float(3), da->Float(4)));
    return 0;
}

DataNode RndTransformable::OnSetLocalRotMat(const DataArray *da) {
    Hmx::Matrix3 m(
        da->Float(2),
        da->Float(3),
        da->Float(4),
        da->Float(5),
        da->Float(6),
        da->Float(7),
        da->Float(8),
        da->Float(9),
        da->Float(10)
    );
    SetLocalRot(m);
    return 0;
}

DataNode RndTransformable::OnSetTransConstraint(const DataArray *da) {
    RndTransformable *trans = 0;
    if (da->Size() > 3)
        trans = da->Obj<RndTransformable>(3);
    SetTransConstraint((Constraint)da->Int(2), trans, false);
    return 0;
}

DataNode RndTransformable::OnGetChildren(const DataArray *da) {
    DataArray *arr = new DataArray((int)mChildren.size());
    int idx = 0;
    FOREACH (it, mChildren) {
        arr->Node(idx++) = *it;
    }
    DataNode ret(arr);
    arr->Release();
    return ret;
}

void RndTransformable::ComputeLocalXfm(const Transform &tf) {
    if (mParent) {
        Transform tf60;
        MultiplyInverse(tf, mParent->WorldXfm(), tf60);
        mLocalXfm = tf60;
    } else {
        mLocalXfm = tf;
    }
    SetDirty();
}

DataNode RndTransformable::OnCopyWorldTransFrom(const DataArray *a) {
    RndTransformable *t = a->Obj<RndTransformable>(2);
    SetWorldXfm(t->WorldXfm());
    return 0;
}

DataNode RndTransformable::OnCopyWorldPosFrom(const DataArray *a) {
    RndTransformable *t = a->Obj<RndTransformable>(2);
    SetWorldPos(t->WorldXfm().v);
    return 0;
}

DataNode RndTransformable::OnGetWorldForward(const DataArray *da) {
    *da->Var(2) = WorldXfm().m.y.x;
    *da->Var(3) = WorldXfm().m.y.y;
    *da->Var(4) = WorldXfm().m.y.z;
    return 0;
}

DataNode RndTransformable::OnGetWorldRight(const DataArray *da) {
    *da->Var(2) = WorldXfm().m.x.x;
    *da->Var(3) = WorldXfm().m.x.y;
    *da->Var(4) = WorldXfm().m.x.z;
    return 0;
}

DataNode RndTransformable::OnGetWorldUp(const DataArray *da) {
    *da->Var(2) = WorldXfm().m.z.x;
    *da->Var(3) = WorldXfm().m.z.y;
    *da->Var(4) = WorldXfm().m.z.z;
    return 0;
}

DataNode RndTransformable::OnGetWorldPos(const DataArray *da) {
    *da->Var(2) = WorldXfm().v.x;
    *da->Var(3) = WorldXfm().v.y;
    *da->Var(4) = WorldXfm().v.z;
    return 0;
}

DataNode RndTransformable::OnGetWorldRot(const DataArray *da) {
    Vector3 v20;
    MakeEuler(WorldXfm().m, v20);
    v20 *= RAD2DEG;
    *da->Var(2) = v20.x;
    *da->Var(3) = v20.y;
    *da->Var(4) = v20.z;
    return 0;
}

DataNode RndTransformable::OnSetLocalRotIndex(const DataArray *a) {
    // Written out in retail (0x823F8E60): the index is read once for the
    // stripped assert and again for the store, after Float(3).
    MILO_ASSERT(a->Int(2) < 3, 0x3A4);
    Vector3 scale;
    Vector3 euler;
    MakeEulerScale(mLocalXfm.m, euler, scale);
    euler[a->Int(2)] = a->Float(3) * DEG2RAD;
    Hmx::Matrix3 m;
    MakeRotMatrix(euler, m, true);
    Scale(scale, m, m);
    SetLocalRot(m);
    return 0;
}

void RndTransformable::Init() {
    REGISTER_OBJ_FACTORY(RndTransformable);
    DataArray *cfg = SystemConfig("rnd");
    cfg->FindData("shadow_plane", sShadowPlane, true);
}

void RndTransformable::DistributeChildren(bool horizontal, float f) {
    std::vector<RndTransformable *> vec;
    FOREACH (it, mChildren) {
        vec.push_back(*it);
    }
    int count = vec.size();
    if (count < 2)
        return;
    else {
        if (horizontal) {
            std::sort(vec.begin(), vec.end(), HorizontalCmp);
        } else {
            std::sort(vec.begin(), vec.end(), VerticalCmp);
            f *= -1;
        }
        int idx = horizontal ? 0 : 2;
        float at = vec[0]->LocalXfm().v[idx];

        for (int i = 1; i < count; i++) {
            Transform t = vec[i]->LocalXfm();
            t.v[idx] = f * i + at;
            vec[i]->SetLocalXfm(t);
        }
    }
}

void RndTransformable::SetLocalRotIndex(int index, float f2) {
    MILO_ASSERT(index < 3, 0x3A4);
    Vector3 v5c;
    Vector3 v68;
    MakeEulerScale(LocalXfm().m, v5c, v68);
    v5c[index] = f2 * DEG2RAD;
    Hmx::Matrix3 m50;
    MakeRotMatrix(v5c, m50, true);
    Scale(v68, m50, m50);
    SetLocalRot(m50);
}

void RndTransformable::TransformTransAnims(const Transform &tf) {
    FOREACH (it, Refs()) {
        RndTransAnim *transAnim = dynamic_cast<RndTransAnim *>(RefPtrOf(it)->RefOwner());
        if (transAnim && transAnim->Trans() == this) {
            TransformKeys(transAnim, tf);
        }
    }
}

void RndTransformable::SetTransParent(RndTransformable *t, bool recalcLocal) {
    MILO_ASSERT(t != this, 0x5D);
    if (mParent != t) {
        if (recalcLocal) {
            Transform tf48;
            Transform tf78;
            if (mParent)
                tf48 = mParent->WorldXfm();
            else
                tf48.Reset();
            if (t)
                tf78 = t->WorldXfm();
            else
                tf78.Reset();
            Invert(tf78, tf78);
            Multiply(tf48, tf78, tf78);
            Multiply(mLocalXfm, tf78, mLocalXfm);
            TransformTransAnims(tf78);
        }
        if (mParent) {
            mParent->mChildren.remove(this);
        }
        mParent = t;
        if (mParent) {
            mParent->mChildren.push_back(this);
        }
    }
    SetDirty();
}

const Transform &RndTransformable::WorldXfm_Force() {
    START_AUTO_TIMER("updateworldxfm");
    mDirty = false;
#ifdef HX_NATIVE
    // X18: the ONLY path the `W == L*parentW` oracle actually models. Tagged
    // BEFORE the constraint arms below, which may overwrite mWorldXfm; those
    // bones are screened out of the gate separately by HasDynamicConstraint().
    mWorldWriterTag = kWorldComposed;
#endif
    if (!mParent) {
        mWorldXfm = mLocalXfm;
    } else if (mConstraint == kConstraintParentWorld) {
        mWorldXfm = mParent->WorldXfm();
    } else if (mConstraint == kConstraintLocalRotate) {
        Multiply(mLocalXfm.v, mParent->WorldXfm(), mWorldXfm.v);
        mWorldXfm.m = mLocalXfm.m;
#ifdef HX_NATIVE
        // Retail (0x823F7A80) has no arm for this constraint: it falls into
        // the full parent multiply below.
    } else if (mConstraint == kConstraintNoParentRotation) {
        Add(mLocalXfm.v, mParent->WorldXfm().v, mWorldXfm.v);
        mWorldXfm.m = mLocalXfm.m;
#endif
    } else {
        Multiply(mLocalXfm, mParent->WorldXfm(), mWorldXfm);
    }
    if (HasDynamicConstraint())
        ApplyDynamicConstraint();
    else
        UpdatedWorldXfm();
    return mWorldXfm;
}

// Retail (TU5) is the OLDER RB3 shape, not DC3's: no mTarget null tests
// (TargetWorld/ShadowTarget/LookAtTarget dereference it unconditionally), the
// billboard reference is always the current camera, there are no SkyBox cases,
// the shadow shear is three plain divides (/fp:fast folds them to one -1/b),
// and every path ends by setting mDirty (Wii: mCache->SetLastBit(1)) -- a bare
// `stb 1, 0x9c`, not a SetDirty_Force() call.  The null guards, and the
// SetDirty_Force() child propagation, survive for the native build only.
//
// Codegen notes (w17-lit, measured with objdiff at the graded ruler):
//  - the camera-relative cases spell Subtract() out as a direct m.y.Set(...):
//    the inline call schedules its loads grouped by base register (95.7),
//    the spelled-out Set gives retail's per-component load/sub order (99.0
//    together with the next item).  kConstraintLookAtTarget keeps Subtract()
//    -- its retail block IS the grouped shape.
//  - kConstraintBillboardXYZ binds a reference to m.z before the copy; that is
//    retail's dead `addi r11, r31, 0x7c` at the head of the case.
//  - RESIDUAL (~1%): within the z and x components we load camWorld before
//    mWorldXfm (retail: mWorldXfm first), and the inlined Scale() tail picks
//    a different register order.  Tried and INERT or worse: named scalars in
//    either order, `-c + v`, a const ref to camWorld.v, a ref to m.y,
//    Vector3 temporaries, copy-then-`-=`.
void RndTransformable::ApplyDynamicConstraint() {
    if (mConstraint == kConstraintTargetWorld) {
#ifdef HX_NATIVE
        if (mTarget)
#endif
            mWorldXfm = mTarget->WorldXfm();
    } else if (mConstraint == kConstraintShadowTarget) {
#ifdef HX_NATIVE
        if (!mTarget) {
            SetDirty_Force();
            return;
        }
#endif
        Transform tf;
        Transpose(mTarget->WorldXfm(), tf);
        Multiply(mWorldXfm, tf, mWorldXfm);
        Plane pl;
        Multiply(sShadowPlane, tf, pl);
        float planeB = pl.b;
        tf.m.Set(1, -pl.a / planeB, 0, 0, 0, 0, 0, -pl.c / planeB, 1);
        tf.v.Set(0, -pl.d / pl.b, 0);
        Multiply(mWorldXfm, tf, mWorldXfm);
        Multiply(mWorldXfm, mTarget->WorldXfm(), mWorldXfm);
    } else if (RndCam::Current()) {
        Vector3 scaleVec;
        const Transform &camWorld = RndCam::Current()->WorldXfm();
        if (mPreserveScale) {
            MakeScale(mWorldXfm.m, scaleVec);
        }
        switch (mConstraint) {
        case kConstraintFastBillboardXYZ:
            mWorldXfm.m = camWorld.m;
            break;
        case kConstraintBillboardXYZ:
            mWorldXfm.m.y.Set(
                mWorldXfm.v.x - camWorld.v.x,
                mWorldXfm.v.y - camWorld.v.y,
                mWorldXfm.v.z - camWorld.v.z
            );
            {
                Vector3 &z = mWorldXfm.m.z;
                z = camWorld.m.z;
            }
            Normalize(mWorldXfm.m, mWorldXfm.m);
            break;
        case kConstraintBillboardZ:
            mWorldXfm.m.y.Set(
                mWorldXfm.v.x - camWorld.v.x,
                mWorldXfm.v.y - camWorld.v.y,
                mWorldXfm.v.z - camWorld.v.z
            );
            if (mPreserveScale)
                Normalize(mWorldXfm.m.z, mWorldXfm.m.z);
            Cross(mWorldXfm.m.y, mWorldXfm.m.z, mWorldXfm.m.x);
            Normalize(mWorldXfm.m.x, mWorldXfm.m.x);
            Cross(mWorldXfm.m.z, mWorldXfm.m.x, mWorldXfm.m.y);
            break;
        case kConstraintBillboardXZ:
            mWorldXfm.m.y.Set(
                mWorldXfm.v.x - camWorld.v.x,
                mWorldXfm.v.y - camWorld.v.y,
                mWorldXfm.v.z - camWorld.v.z
            );
            Normalize(mWorldXfm.m.y, mWorldXfm.m.y);
            Cross(mWorldXfm.m.y, mWorldXfm.m.z, mWorldXfm.m.x);
            Normalize(mWorldXfm.m.x, mWorldXfm.m.x);
            Cross(mWorldXfm.m.x, mWorldXfm.m.y, mWorldXfm.m.z);
            break;
        case kConstraintLookAtTarget:
#ifdef HX_NATIVE
            if (mTarget)
#endif
            {
                Subtract(mTarget->WorldXfm().v, mWorldXfm.v, mWorldXfm.m.y);
                Normalize(mWorldXfm.m, mWorldXfm.m);
            }
            break;
        default:
            break;
        }
        if (mPreserveScale)
            Scale(scaleVec, mWorldXfm.m, mWorldXfm.m);
    }
#ifdef HX_NATIVE
    // Native keeps propagating to children (DC3 behaviour the native renderer
    // was validated against); retail only re-marks this node.
    SetDirty_Force();
#else
    mDirty = true;
#endif
}
