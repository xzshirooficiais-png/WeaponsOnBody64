#include <mod/amlmod.h>
#include <mod/logger.h>

#include <game_sa/entity/Ped.h>
#include <game_sa/entity/Weapon.h>
#include <game_sa/other/WeaponInfo.h>
#include <game_sa/other/CutsceneMgr.h>
#include <game_sa/engine/ModelInfo.h>
#include <game_sa/Events.h>

#include <renderware/RpClump.h>
#include <renderware/RpAtomic.h>
#include <renderware/RwMatrix.h>
#include <renderware/RwFrame.h>

MYMOD(net.xzshiro.weaponsonbody, WeaponsOnBody, 1.0.0, xzshiro)
BEGIN_DEPLIST()
    ADD_DEPENDENCY_VER(net.rusjj.aml, 1.3)
END_DEPLIST()

uintptr_t pGTASA = 0;
void* hGTASA = nullptr;

typedef CPed* (*FindPlayerPedFn)(int playerId);
typedef void (*RequestModelFn)(int modelId, int flags);
typedef void (*LoadAllRequestedModelsFn)(bool onlyQuickRequests);

static FindPlayerPedFn fnFindPlayerPed = nullptr;
static RequestModelFn fnRequestModel = nullptr;
static LoadAllRequestedModelsFn fnLoadAllModels = nullptr;

struct BodyPose
{
    int boneId;      // 3 = BONE_SPINE1 (back of torso), 2 = BONE_PELVIS (waist)
    RwV3d offset;
    RwV3d rotDeg;
};

struct AttachedSlot
{
    int weaponId = 0;
    int modelId = -1;
    RpAtomic* atomic = nullptr;
    RwFrame* frame = nullptr;
    BodyPose pose{};
};

static AttachedSlot g_Slots[4]; // 0=BackPrimary, 1=RightWaist, 2=LeftWaist, 3=Melee
static int g_PendingModelIds[4] = { -1, -1, -1, -1 };

static void DestroySlotVisual(AttachedSlot& slot)
{
    if (slot.atomic)
    {
        RpAtomicSetFrame(slot.atomic, nullptr);
        RpAtomicDestroy(slot.atomic);
        slot.atomic = nullptr;
    }
    if (slot.frame)
    {
        RwFrameDestroy(slot.frame);
        slot.frame = nullptr;
    }
    slot.weaponId = 0;
    slot.modelId = -1;
}

static void DestroyAllSlots()
{
    for (int i = 0; i < 4; ++i)
    {
        DestroySlotVisual(g_Slots[i]);
        g_PendingModelIds[i] = -1;
    }
}

static int GetWeaponModelId(eWeaponType wepType)
{
    CWeaponInfo* info = CWeaponInfo::GetWeaponInfo(wepType, 1);
    return info ? info->m_nModelId : -1;
}

static RpAtomic* ExtractFirstAtomic(CBaseModelInfo* mi)
{
    if (!mi || !mi->m_pRwObject) return nullptr;

    RpClump* clump = mi->m_pRwClump;
    if (clump && clump->object.type == rpCLUMP)
    {
        RpAtomic* found = nullptr;
        RpClumpForAllAtomics(clump, [](RpAtomic* atomic, void* data) -> RpAtomic*
        {
            RpAtomic** out = (RpAtomic**)data;
            if (!*out && atomic && atomic->geometry) *out = atomic;
            return atomic;
        }, &found);
        return found;
    }
    return nullptr;
}

static BodyPose GetBackPose(int wepId)
{
    BodyPose p{ 3, { 0.08f, -0.14f, -0.02f }, { 90.0f, 38.0f, 0.0f } };
    if (wepId == 25 || wepId == 27)       { p.offset = { 0.10f, -0.14f,  0.02f }; }
    else if (wepId == 33 || wepId == 34)  { p.offset = { 0.12f, -0.145f, 0.03f }; p.rotDeg.y = 40.0f; }
    else if (wepId == 29)                 { p.offset = { 0.07f, -0.135f, 0.00f }; p.rotDeg.y = 36.0f; }
    else if (wepId == 35 || wepId == 36)  { p.offset = { 0.08f, -0.175f, 0.02f }; p.rotDeg.y = 52.0f; }
    else if (wepId == 37 || wepId == 38)  { p.offset = { 0.08f, -0.20f,  0.02f }; p.rotDeg.y = 50.0f; }
    else if (wepId == 9)                  { p.offset = { 0.07f, -0.165f, 0.00f }; p.rotDeg.y = 42.0f; }
    return p;
}

static BodyPose GetRightWaistPose(int wepId)
{
    BodyPose p{ 2, { -0.02f, 0.02f, 0.19f }, { 0.0f, 90.0f, 0.0f } };
    if (wepId == 23)                      { p.offset.x =  0.01f; }
    else if (wepId == 28 || wepId == 32)  { p.offset.x = -0.01f; p.offset.z = 0.195f; }
    else if (wepId == 26)                 { p.offset = { 0.02f, 0.01f, 0.20f }; }
    return p;
}

static BodyPose GetLeftWaistPose(int wepId)
{
    BodyPose p{ 2, { 0.00f, 0.04f, -0.19f }, { 0.0f, 0.0f, 90.0f } };
    if (wepId == 18)       { p.offset = { -0.02f,  0.03f, -0.19f }; }
    else if (wepId == 39)  { p.offset = {  0.00f, -0.02f, -0.20f }; p.rotDeg = { 0.0f, 90.0f, 0.0f }; }
    return p;
}

static BodyPose GetMeleePose(int wepId)
{
    BodyPose p{ 3, { 0.06f, -0.155f, 0.03f }, { 90.0f, -42.0f, 0.0f } };
    if (wepId == 8)       { p.offset = { 0.08f, -0.15f, 0.02f }; p.rotDeg.y = -48.0f; }
    else if (wepId == 6)  { p.offset = { 0.05f, -0.16f, 0.02f }; p.rotDeg.y = -40.0f; }
    else if (wepId == 3)  { p.boneId = 2; p.offset = { -0.02f, -0.07f, -0.18f }; p.rotDeg = { 0.0f,  95.0f, 0.0f }; }
    else if (wepId == 4)  { p.boneId = 2; p.offset = {  0.02f, -0.08f,  0.17f }; p.rotDeg = { 0.0f, 100.0f, 0.0f }; }
    return p;
}

static void SyncSlot(int slotIdx, int desiredWep, int desiredModel, const BodyPose& pose)
{
    AttachedSlot& slot = g_Slots[slotIdx];
    g_PendingModelIds[slotIdx] = desiredModel;

    if (desiredWep <= 0 || desiredModel <= 0)
    {
        if (slot.weaponId != 0) DestroySlotVisual(slot);
        return;
    }

    if (slot.weaponId != desiredWep || slot.modelId != desiredModel)
    {
        DestroySlotVisual(slot);

        CBaseModelInfo* mi = CModelInfo::ms_modelInfoPtrs[desiredModel];
        RpAtomic* src = ExtractFirstAtomic(mi);
        if (!src) return; // Wait until model is streamed in processScriptsEvent

        RpAtomic* clone = RpAtomicClone(src);
        RwFrame* frame = RwFrameCreate();
        if (!clone || !frame)
        {
            if (clone) RpAtomicDestroy(clone);
            if (frame) RwFrameDestroy(frame);
            return;
        }

        clone->renderCallBack = AtomicDefaultRenderCallBack;
        RpAtomicSetFrame(clone, frame);

        slot.weaponId = desiredWep;
        slot.modelId = desiredModel;
        slot.atomic = clone;
        slot.frame = frame;
        slot.pose = pose;
    }
    else
    {
        slot.pose = pose;
    }
}

static void UpdateAllSlotsForPed(CPed* ped)
{
    int heldWep = (int)ped->m_aWeapons[ped->m_nSelectedWepSlot].m_eWeaponType;

    // 1. Primary Back Weapon
    int backWep = 0, backModel = -1;
    if (heldWep != 46)
    {
        const int prioritySlots[] = { 6, 4, 7, 8, 5, 2 };
        for (int s : prioritySlots)
        {
            CWeapon& w = ped->m_aWeapons[s];
            int id = (int)w.m_eWeaponType;
            if (id <= 0 || id == heldWep) continue;
            if (s == 4 && id == 26) continue; // Sawnoff goes to waist
            if (s == 5 && id != 29) continue; // Only MP5 on back
            if (s == 2 && id != 9)  continue; // Only Chainsaw on back
            if (s != 2 && w.m_nAmmoTotal == 0) continue;

            int mid = GetWeaponModelId(w.m_eWeaponType);
            if (mid > 0) { backWep = id; backModel = mid; break; }
        }
    }
    SyncSlot(0, backWep, backModel, GetBackPose(backWep));

    // 2. Right Waist Secondary
    int wrWep = 0, wrModel = -1;
    {
        CWeapon& w3 = ped->m_aWeapons[3];
        int id3 = (int)w3.m_eWeaponType;
        if (id3 > 0 && w3.m_nAmmoTotal > 0)
        {
            if (id3 != heldWep) { wrWep = id3; wrModel = GetWeaponModelId(w3.m_eWeaponType); }
        }
        else
        {
            CWeapon& w5 = ped->m_aWeapons[5];
            int id5 = (int)w5.m_eWeaponType;
            if ((id5 == 28 || id5 == 32) && w5.m_nAmmoTotal > 0 && id5 != heldWep)
            {
                wrWep = id5; wrModel = GetWeaponModelId(w5.m_eWeaponType);
            }
            if (wrWep <= 0)
            {
                CWeapon& w4 = ped->m_aWeapons[4];
                int id4 = (int)w4.m_eWeaponType;
                if (id4 == 26 && w4.m_nAmmoTotal > 0 && id4 != heldWep)
                {
                    wrWep = id4; wrModel = GetWeaponModelId(w4.m_eWeaponType);
                }
            }
        }
    }
    SyncSlot(1, wrWep, wrModel, GetRightWaistPose(wrWep));

    // 3. Left Waist Throwables
    int wlWep = 0, wlModel = -1;
    {
        CWeapon& w9 = ped->m_aWeapons[9];
        int id9 = (int)w9.m_eWeaponType;
        if ((id9 == 16 || id9 == 17 || id9 == 18 || id9 == 39) && w9.m_nAmmoTotal > 0 && id9 != heldWep)
        {
            wlWep = id9; wlModel = GetWeaponModelId(w9.m_eWeaponType);
        }
    }
    SyncSlot(2, wlWep, wlModel, GetLeftWaistPose(wlWep));

    // 4. Melee Slot (Slot 1 IDs 2..8)
    int mlWep = 0, mlModel = -1;
    {
        CWeapon& w1 = ped->m_aWeapons[1];
        int id1 = (int)w1.m_eWeaponType;
        if (id1 >= 2 && id1 <= 8 && id1 != heldWep)
        {
            mlWep = id1; mlModel = GetWeaponModelId(w1.m_eWeaponType);
        }
    }
    SyncSlot(3, mlWep, mlModel, GetMeleePose(mlWep));
}

static void RenderAttachedWeapons(CPed* ped)
{
    if (!ped || !ped->m_pRwClump || ped->m_pRwClump->object.type != rpCLUMP) return;

    static const RwV3d axisX = { 1.0f, 0.0f, 0.0f };
    static const RwV3d axisY = { 0.0f, 1.0f, 0.0f };
    static const RwV3d axisZ = { 0.0f, 0.0f, 1.0f };

    for (int i = 0; i < 4; ++i)
    {
        AttachedSlot& slot = g_Slots[i];
        if (!slot.atomic || !slot.frame) continue;

        RwFrame* boneFrame = CClumpModelInfo::GetFrameFromId(ped->m_pRwClump, slot.pose.boneId);
        if (!boneFrame) continue;

        RwMatrix boneMat;
        CPedIK::GetWorldMatrix(boneFrame, &boneMat);

        slot.frame->modelling = boneMat;
        RwMatrixTranslate(&slot.frame->modelling, &slot.pose.offset, (RwOpCombineType)1);
        if (slot.pose.rotDeg.x != 0.0f) RwMatrixRotate(&slot.frame->modelling, &axisX, slot.pose.rotDeg.x, (RwOpCombineType)1);
        if (slot.pose.rotDeg.y != 0.0f) RwMatrixRotate(&slot.frame->modelling, &axisY, slot.pose.rotDeg.y, (RwOpCombineType)1);
        if (slot.pose.rotDeg.z != 0.0f) RwMatrixRotate(&slot.frame->modelling, &axisZ, slot.pose.rotDeg.z, (RwOpCombineType)1);
        RwMatrixUpdate(&slot.frame->modelling);
        RwFrameUpdateObjects(slot.frame);

        if (slot.atomic->renderCallBack) slot.atomic->renderCallBack(slot.atomic);
        else AtomicDefaultRenderCallBack(slot.atomic);
    }
}

DECL_HOOKv(PlayerPedRender, CPed* self)
{
    PlayerPedRender(self);

    if (!self || !self->IsPlayer()) return;
    if (CCutsceneMgr::ms_running || self->bInVehicle || !self->IsAlive())
    {
        DestroyAllSlots();
        return;
    }

    UpdateAllSlotsForPed(self);
    RenderAttachedWeapons(self);
}

ON_MOD_LOAD()
{
    logger->SetTag("WeaponsOnBody");

    pGTASA = aml->GetLib("libGTASA.so");
    hGTASA = aml->GetLibHandle("libGTASA.so");

    fnFindPlayerPed = (FindPlayerPedFn)aml->GetSym(hGTASA, "_Z13FindPlayerPedi");
    fnRequestModel  = (RequestModelFn)aml->GetSym(hGTASA, "_ZN10CStreaming12RequestModelEii");
    fnLoadAllModels = (LoadAllRequestedModelsFn)aml->GetSym(hGTASA, "_ZN10CStreaming22LoadAllRequestedModelsEb");

    HOOKPLT(PlayerPedRender, pGTASA + BYBIT(0x6692D4, 0x833190));

    Events::processScriptsEvent += []()
    {
        if (CCutsceneMgr::ms_running) return;
        if (fnFindPlayerPed && !fnFindPlayerPed(-1)) return;
        if (!fnRequestModel || !fnLoadAllModels) return;

        bool requested = false;
        for (int i = 0; i < 4; ++i)
        {
            int mid = g_PendingModelIds[i];
            if (mid <= 0) continue;
            CBaseModelInfo* mi = CModelInfo::ms_modelInfoPtrs[mid];
            if (mi && !mi->m_pRwObject)
            {
                fnRequestModel(mid, 0);
                requested = true;
            }
        }
        if (requested) fnLoadAllModels(false);
    };
}
