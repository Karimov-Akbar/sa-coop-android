#include "features/aml-compat/Middle210.h"

namespace coop::amlcompat {

namespace {

#ifdef __aarch64__
#define WAY(name, code) \
    __attribute__((naked)) void name() { asm(code "br x17\n"); }
#else  // the table's test on the PC
#define WAY(name, code) \
    void name() {}
#endif

// CCarCtrl::GenerateOneRandomCar, the lane of a new car: the car is in x19 (x11 in 2.10), the number of lanes in w27 (w22)
WAY(LaneIn, "str x22, [sp, #-16]!\n mov x11, x19\n mov w22, w27\n")
WAY(LaneOut, "ldr x22, [sp], #16\n")
// CCarCtrl::PickNextNodeRandomly, a change of lane: the car is on the stack (x19 in 2.10), in x1 afterwards
WAY(ChangeIn, "str x19, [sp, #-16]!\n ldur x19, [x29, #-0x78]\n")
WAY(ChangeOut, "mov x1, x19\n ldr x19, [sp], #16\n")
// CCoronas::RenderSunReflection, the end of its loop: the four stores the jump lies over, then the vertex, its colours and
// the counter as 2.10 has them (x9, x28, s4, s5 and w26, which is one more there)
WAY(SunIn,
    "stp s4, s8, [x8, #0x94]\n stp s1, s0, [x8, #0xb4]\n stur d9, [x8, #0xac]\n str d10, [x8, #0xd0]\n"
    "stp x26, x28, [sp, #-16]!\n mov x9, x8\n fmov x28, d10\n fmov s5, s4\n fmov s4, s3\n add w26, w26, #1\n")
WAY(SunOut, "ldp x26, x28, [sp], #16\n")

// ---- JPatch 1.11, the first half of its settings (22.12)
// FixDrowningDamageHighFPS
WAY(DrownIn, "fmul s0, s0, s1\n")
WAY(DrownOut, "mov x1, x19\n mov w5, wzr\n")
// FixBoatBrakeHighFPS (CBoat::ProcessControlInputs): this build does not keep its caller's s8, which the mod's code
// uses
WAY(BoatIn, "str d8, [sp, #-16]!\n fmov s8, s1\n fmov s2, s0\n ldr s0, [x19, #0x60c]\n")
WAY(BoatOut, "ldr d8, [sp], #16\n")
// FixCollisionDamagePiece (CPhysical::SetDamagedPieceRecord): the same with s8 and x22; the four instructions the
// jump lies over: x21 = the point, its fourth number on the stack; s1 = the direction
WAY(PieceIn, "mov x21, x2\n str q1, [sp]\n str d8, [sp, #-32]!\n str x22, [sp, #16]\n fmov s8, s1\n")
WAY(PieceOut, "ldr x22, [sp, #16]\n ldr d8, [sp], #32\n")
// FixOnscreenTimerHighFPS (COnscreenTimer::Process): the scripts' memory is in x9 and the counter in x10 (the other
// way round in 2.10)
WAY(TimerIn, "mov x10, x9\n")
WAY(TimerOut, "mov x16, x10\n mov x10, x9\n mov x9, x16\n cmp w12, #1\n")
// FixGangWarTimersHighFPS (CGangWars::Update): the timer's address is in x9 (x8), what is left is wanted in w8 (w9)
// with its flags
WAY(GangIn, "mov x8, x9\n")
WAY(GangOut, "mov x16, x8\n mov w8, w9\n mov x9, x16\n cmp w8, #0\n")
// FixStuntJumpTimerHighFPS (CStuntJumpManager::Update): the same registers, and the game adds by itself: w8 = the
// step, w10 = the old value
WAY(JumpIn, "mov x8, x9\n")
WAY(JumpOut, "mov x16, x8\n mov w8, w10\n mov w10, w9\n mov x9, x16\n")
// FixStuntRecordTimersHighFPS (CPlayerInfo::Process): the old value is in w10 (w9); where the game adds by itself the
// mod's sum is taken off
WAY(RecordIn, "mov w9, w10\n")
WAY(RecordOut, "sub w10, w10, w9\n")
// FixKnockdownTimerHighFPS (CTaskSimpleFall::ProcessPed): x0 is kept in x19 over the jump
WAY(KnockIn, "mov x19, x0\n")
WAY(KnockOut, "mov w16, w8\n mov w8, w9\n mov w9, w16\n")
// ---- JPatch 1.11, the second half of its settings
// FixChassisSwingingHighFPS (CAutomobile::PreRender): the mod turns one of three angles in 2.10's frame, at sp + 0x70; here
// they are at x29 - 0x90
WAY(ChassisIn, "sub sp, sp, #0xf0\n ldur q0, [x29, #-0x90]\n str q0, [sp, #0x70]\n")
WAY(ChassisOut, "ldr q0, [sp, #0x70]\n stur q0, [x29, #-0x90]\n add sp, sp, #0xf0\n")
// SP_AIAccuracyAfterVehicle (CWeapon::TargetWeaponRangeMultiplier): this build's calls nothing and keeps x30; its far end
// wants 3.0 in s0
WAY(AccuracyIn, "stp x29, x30, [sp, #-16]!\n")
WAY(AccuracyNext, "ldp x29, x30, [sp], #16\n")
WAY(AccuracyFar, "ldp x29, x30, [sp], #16\n fmov s0, #3.0\n")
// WidgetHoldingMaxShift (CWidget::Update): where the touch began is in x21 (x20 in 2.10)
WAY(HoldIn, "str x20, [sp, #-16]!\n mov x20, x21\n")
WAY(HoldOut, "ldr x20, [sp], #16\n fabs s0, s0\n fcmp s0, s8\n")
// RoadsignFontHQ (CCustomRoadsignMgr::CreateRoadsignTexture): the pixels of the two rasters are in x8 and x9 (x0 and x8)
WAY(SignSize, "stur x8, [x29, #-8]\n")
WAY(SignIn, "mov x0, x8\n mov x8, x9\n")
WAY(SignNext, "mov x0, x20\n")
// FixColoredVehicleLights (CVehicleModelInfo::SetEditableMaterialsCB): the texture is in x23 (x24); the colour and the
// material are wanted afterwards
WAY(LightsIn, "mov x24, x23\n")
WAY(LightsOut, "and w9, w21, #0xffffff\n sub x0, x20, #8\n")
// FixVehicleTurningHighFPS (CAutomobile::ProcessCarWheelPair): the turning mass is in s0 (s7); after it the game has its
// numbers in registers (0xBB03126F: -0.002)
WAY(SteerIn, "ldr x8, [x19, #0x18]\n fmov s7, s0\n")
WAY(SteerOut,
    "ldr x8, [x19, #0x18]\n ldr s5, [x8, #8]\n mov x0, x19\n mov w16, #0x126f\n movk w16, #0xbb03, lsl #16\n"
    "fmov s3, w16\n fmov s2, #1.0\n")
// IdleCamera (CCam::Process_FollowPed_SA): the ped is in x19 and the camera in x20 (the other way round in 2.10); the mod
// gives the square of the speed without its z, which is in s2, and the game compares with 0.0001 in w8
WAY(IdleIn, "stp x19, x20, [sp, #-16]!\n mov x16, x19\n mov x19, x20\n mov x20, x16\n")
WAY(IdleOut, "ldp x19, x20, [sp], #16\n mov w8, #0xb717\n movk w8, #0x38d1, lsl #16\n fmov s1, s2\n")
// SP_WeatherPedReplies (CPedToPlayerConversations::Update): the last argument of CPed::Say
WAY(ReplyIn, "mov w5, wzr\n")
// OptimizeShaderLookup (emu_ShaderListCompile): the table is in x27 (x22), the place in the list in x26 (x25), the
// shader's row goes to x28 (x26); x10 - x12 are free there
WAY(ListIn, "mov x10, x22\n mov x11, x25\n mov x12, x26\n mov x22, x27\n mov x25, x26\n")
WAY(ListOut, "mov w28, w26\n mov x22, x10\n mov x25, x11\n mov x26, x12\n")

}  // namespace

const Middle kMiddle[] = {
    // CHeli::GenerateHeli: the helicopter gets its pilot from the mod, not from SetUpDriver
    {0x695D30, 0x6C9E28, 4, nullptr}, {0x695D44, 0x6C9E3C, 0, nullptr},
    // CHandObject's constructor: hands without a texture
    {0x53B4F0, 0x5389F8, 16, nullptr}, {0x53B514, 0x538A1C, 0, nullptr},
    // AudioScreen's constructor: the row of the radio stations
    {0x3638A4, 0x716EEC, 4, nullptr}, {0x3638C0, 0x716F08, 0, nullptr},
    {0x3AC658, 0x3C9540, 16, LaneIn}, {0x3AC66C, 0x3C9554, 0, LaneOut},
    {0x3AED1C, 0x3CB9B0, 16, ChangeIn}, {0x3AED38, 0x3CB9D4, 0, ChangeOut},
    // CWeapon::FireSniper: the shot at the moon
    {0x702C18, 0x6FBBB0, 4, nullptr}, {0x702C34, 0x6FBBCC, 0, nullptr},
    // CClouds::Render: the moon, the stars, the clouds low at the horizon
    {0x6C2BD4, 0x5CAC20, 16, nullptr}, {0x6C2E98, 0x5CAEE4, 0, nullptr},
    {0x6C2FDC, 0x5CAFF4, 4, nullptr}, {0x6C30EC, 0x5CB0D8, 0, nullptr},
    {0x6C32D4, 0x5CB2C0, 4, nullptr}, {0x6C3380, 0x5CB36C, 0, nullptr},
    // CPickup::Update: where the object stands
    {0x3E4B04, 0x4036C4, 16, nullptr}, {0x3E4B60, 0x403704, 0, nullptr},
    // CPickups::DoCollectableEffects, DoMoneyEffects, DoPickUpEffects: the turning
    {0x3E80FC, 0x406998, 16, nullptr}, {0x3E827C, 0x406B0C, 0, nullptr},
    {0x3E82A4, 0x406B4C, 16, nullptr}, {0x3E842C, 0x406CD0, 0, nullptr},
    {0x3E7CDC, 0x4065B0, 16, nullptr}, {0x3E7E68, 0x406714, 0, nullptr},
    // CGangWars::PickZoneToAttack: zones outside Los Santos; AddKillToProvocation: whose death counts
    {0x3D082C, 0x3EEB5C, 4, nullptr}, {0x3D085C, 0x3EEB8C, 0, nullptr},
    {0x3D39A4, 0x3F1B20, 16, nullptr}, {0x3D39B4, 0x3F1B30, 0, nullptr}, {0x3D3A44, 0x3F1BA4, 0, nullptr},
    // CRealTimeShadowManager::DoShadowThisFrame: the player's shadow by the setting too
    {0x6DCFF0, 0x5E6230, 4, nullptr}, {0x6DD014, 0x5E6244, 0, nullptr},
    // CCarCtrl::PossiblyRemoveVehicle, CPopulation::ManagePed: off the screen they go as late as on it
    {0x3B06E0, 0x3CD2A4, 4, nullptr}, {0x3B0728, 0x3CD310, 0, nullptr},
    {0x5CDAF8, 0x5C1A0C, 4, nullptr}, {0x5CDBE4, 0x5C1AB4, 0, nullptr},
    // CTaskComplexEnterCar::CreateNextSubTask: one pulled out of a car leaves it, not "and dies"
    {0x5FF4C4, 0x635DD4, 4, nullptr}, {0x5FF4DC, 0x636160, 0, nullptr},
    {0x6C6EB4, 0x5CF2E0, 16, SunIn}, {0x6C6E00, 0x5CF240, 0, SunOut}, {0x6C6EC4, 0x5CF2F4, 0, SunOut},
    // ---- JPatch 1.11, the first half of its settings
    // FixDrowningDamageHighFPS
    {0x5C3070, 0x5B7A2C, 16, DrownIn}, {0x5C3080, 0x5B7A48, 0, DrownOut},
    // FixEngineFireDamageHighFPS
    {0x67125C, 0x6A4044, 16, nullptr}, {0x67126C, 0x6A4054, 0, nullptr},
    // WeaponPenaltyIfDied (off for co-op, but the place is there)
    {0x3CE290, 0x3EBF20, 16, nullptr}, {0x3CE2A8, 0x3EBF38, 0, nullptr},
    // FixEnterVehicleTasks
    {0x4EF274, 0x4AEEAC, 4, nullptr}, {0x4EF2F4, 0x4AEF2C, 0, nullptr},
    // FixPedSpecInShaders
    {0x264A94, 0x79BDD8, 4, nullptr}, {0x264B34, 0x79BE90, 0, nullptr},
    // FixEntityFadeOut
    {0x253514, 0x73E9E8, 4, nullptr}, {0x253524, 0x73E9F4, 0, nullptr},
    // CollisionCacheSizeBump
    {0x39C2C8, 0x3B872C, 4, nullptr}, {0x39C360, 0x3B8784, 0, nullptr},
    // FixUncrouchedStealthKill
    {0x65354C, 0x68A18C, 4, nullptr}, {0x654A20, 0x68A8F8, 0, nullptr},
    // RemoveAskingToRate
    {0x411ACC, 0x41A974, 4, nullptr}, {0x411AD8, 0x41A978, 0, nullptr},
    // FixAudioPauseRestart
    {0x4867E4, 0x393590, 4, nullptr}, {0x486808, 0x3935B4, 0, nullptr},
    // FixStreamingDistScale
    {0x4BBB38, 0x471C48, 16, nullptr}, {0x4BBB50, 0x471C60, 0, nullptr},
    // CompletelyClearCameraBuffer
    {0x4D7DB4, 0x497D80, 4, nullptr}, {0x4D7E2C, 0x497DF0, 0, nullptr},
    // MIX_DuckAnyWeapon
    {0x6614F4, 0x6978F0, 4, nullptr}, {0x661590, 0x697990, 0, nullptr},
    // FixRadarStreaming
    {0x5283D4, 0x51DA3C, 4, nullptr}, {0x5283EC, 0x51DA4C, 0, nullptr},
    // AllowLicensePlatesForAllCars
    {0x6A5E84, 0x6D98D4, 4, nullptr}, {0x6A5EC8, 0x6D9914, 0, nullptr}, {0x6A5F58, 0x6D999C, 4, nullptr},
    {0x6A5F68, 0x6D99AC, 0, nullptr},
    // FixBoatBrakeHighFPS
    {0x68DB10, 0x6C1630, 16, BoatIn}, {0x68DB20, 0x6C1640, 0, BoatOut},
    // FixCollisionDamagePiece
    {0x4E0CC4, 0x4A1054, 16, PieceIn}, {0x4E0CD4, 0x4A1064, 0, PieceOut},
    // ThrownProjectilesAccuracy
    {0x700F70, 0x6F9F6C, 4, nullptr}, {0x701074, 0x6FA00C, 0, nullptr},
    // FixVehicleDetachmentAtRot
    {0x4EA3B8, 0x4AAF74, 4, nullptr}, {0x4EA5D0, 0x4AAFF4, 0, nullptr},
    // FixVehicleShadows
    {0x6DDF14, 0x5E7170, 4, nullptr}, {0x6DDFDC, 0x5E72A8, 0, nullptr},
    // FixOnscreenTimerHighFPS
    {0x3DB0D4, 0x3F8C78, 16, TimerIn}, {0x3DB0E4, 0x3F8C88, 0, TimerOut},
    // FixGangWarTimersHighFPS
    {0x3D18E0, 0x3EF9D0, 16, GangIn}, {0x3D18F0, 0x3EF9E0, 0, GangOut}, {0x3D1A10, 0x3EFADC, 16, GangIn},
    {0x3D1A20, 0x3EFAEC, 0, GangOut},
    // FixStuntJumpTimerHighFPS
    {0x43077C, 0x450720, 16, JumpIn}, {0x43078C, 0x450730, 0, JumpOut}, {0x430948, 0x45066C, 16, nullptr},
    {0x430958, 0x450680, 0, nullptr},
    // FixStuntRecordTimersHighFPS
    {0x4ED984, 0x4AD564, 16, RecordIn}, {0x4ED994, 0x4AD578, 0, nullptr}, {0x4EE1D4, 0x4ADF5C, 16, nullptr},
    {0x4EE1E4, 0x4ADF6C, 0, RecordOut}, {0x4EE244, 0x4ADFD8, 16, nullptr}, {0x4EE254, 0x4ADFEC, 0, nullptr},
    {0x4EE4D0, 0x4AE3B8, 16, nullptr}, {0x4EE4E0, 0x4AE3C8, 0, RecordOut}, {0x4EE938, 0x4AE4D0, 16, nullptr},
    {0x4EE948, 0x4AE4E0, 0, RecordOut}, {0x4EECEC, 0x4AE94C, 16, nullptr}, {0x4EECFC, 0x4AE960, 0, nullptr},
    // FixKnockdownTimerHighFPS
    {0x6442F8, 0x679E34, 16, KnockIn}, {0x644308, 0x679E44, 0, KnockOut}, {0x644364, 0x679EB4, 16, nullptr},
    {0x644374, 0x679EC8, 0, nullptr},
    // FixShutDoorAtHighSpeed
    {0x6914F8, 0x6C5334, 16, nullptr}, {0x691508, 0x6C5348, 0, nullptr},
    // ---- JPatch 1.11, the second half of its settings
    // FixChassisSwingingHighFPS; SP_AIAccuracyAfterVehicle; WidgetHoldingMaxShift
    {0x67B730, 0x6AEBA8, 16, ChassisIn}, {0x67B744, 0x6AEBB8, 0, ChassisOut},
    {0x704A74, 0x6FDDC0, 16, AccuracyIn}, {0x704A88, 0x6FDDD8, 0, AccuracyNext}, {0x704B04, 0x6FDE68, 0, AccuracyFar},
    {0x371F44, 0x503D8C, 16, HoldIn}, {0x371F54, 0x503D9C, 0, HoldOut},
    // RoadsignFontHQ: the size of the texture, then the letters
    {0x6C9190, 0x5D1938, 16, nullptr}, {0x6C91A0, 0x5D1948, 0, SignSize},
    {0x6C91FC, 0x5D19A4, 16, SignIn}, {0x6C94D4, 0x5D1C7C, 0, SignNext},
    // PlaneExplodeDisappearFix: over the hiding of those aboard (CPlane::BlowUpCar)
    {0x69D698, 0x6D0B30, 4, nullptr}, {0x69D770, 0x6D0C08, 0, nullptr},
    // SP_FixWeaponsRendering (CPed::Render); SP_PassengersCommentRunOver (CPed::KillPedWithCar)
    {0x59D4DC, 0x58FB88, 16, nullptr}, {0x59D520, 0x58FBC8, 0, nullptr},
    {0x5A648C, 0x598DEC, 16, nullptr}, {0x5A649C, 0x598DFC, 0, nullptr},
    // FixColoredVehicleLights; FixVehicleTurningHighFPS; IdleCamera; SP_WeatherPedReplies
    {0x4600A4, 0x53557C, 16, LightsIn}, {0x4600F8, 0x5355D0, 0, LightsOut}, {0x4600B8, 0x535594, 0, LightsOut},
    {0x677344, 0x6AA6FC, 16, SteerIn}, {0x677358, 0x6AA70C, 0, SteerOut},
    {0x4A3E18, 0x458818, 16, IdleIn}, {0x4A3E28, 0x458830, 0, IdleOut},
    {0x3C7A40, 0x3E4CA8, 16, ReplyIn}, {0x3C7A50, 0x3E4CB8, 0, nullptr},
    // OptimizeShaderLookup: both users of the table by one number (EmuShader::AssignShader, emu_ShaderListCompile)
    {0x2530CC, 0x73E5CC, 16, nullptr}, {0x2530DC, 0x73E5DC, 0, nullptr},
    {0x25410C, 0x73F720, 16, ListIn}, {0x25411C, 0x73F730, 0, ListOut},
    // MTA_FixIceFloor (CPed::UpdatePosition)
    {0x597CEC, 0x589E50, 16, nullptr}, {0x597CFC, 0x589E60, 0, nullptr}, {0x597E34, 0x589FB8, 0, nullptr},
    // SP_FixBikerCopDriveBy, FixVehicleAlphaDepth, MeleeLockOnAnyPed: who called their hook. FixWaterPhysics: a variable of the
    // mod's own, which it keeps over a function of 2.10
    {0x3A6DA0, 0x3C3AB8, kKept, nullptr}, {0x38D750, 0x362978, kKept, nullptr}, {0x65409C, 0x689C98, kKept, nullptr},
    {0x692B14, kWaterStep, kKept, nullptr},
};
const size_t kMiddleCount = sizeof kMiddle / sizeof kMiddle[0];

const Word kWords[] = {
    // CHeli::PreRender: the hour the light goes on (mov w0, #19, the game's own number in both builds)
    {0x694FB4, 0x52800260, 0x6C90F4, 0x52800260},
    // CGangWars::StartOffensiveGangWar, only Grove Street's own zone is not attacked: 2.10 tests Gang1 | 2 == 2 and State2 one
    // after the other, this build (Gang1 & ~2) | State2 at once. cmp w8, #1; ccmp w9, #0, #0, ne; b.ne past the war's start
    {0x3CFF98, kNop, 0x3EE260, 0x7100051F},
    {0x3CFF9C, 0x7100051F, 0x3EE26C, 0x7A401920},
    {0x3CFFA0, 0x54001140, 0x3EE270, 0x54000FE1},
    // CMirrors::RenderReflections: round the player's place, not the neck's bone, outside a cutscene
    {0x6E9508, kNop, 0x5F3B14, kNop},
    // CMirrors::CreateBuffer: 1024 a side at the highest setting, not 512 (mov w9, #0x400; here the number is in w8)
    {0x6E8F60, 0x52808009, 0x5F3540, 0x52808008},
    // how far a light's spot on the ground is seen, 120 m for 40 (CTrafficLights::DisplayActualLight, CFireManager::Update):
    // 2.10 reads the number off its .rodata, here it is in the code (mov w8 / w26, #0x42F00000)
    {0x4331A4, 0xBD419506, 0x451F14, 0x52A85E08},
    {0x4D3904, 0xBD419508, 0x4934F0, 0x52A85E1A},
    // OpenAL's output at 44100 Hz for 22050 (CAEAudioHardware::InitOpenALListener): 2.10 has the number in .rodata, a mod
    // opens it and writes it itself; here it is in the code (movk x8, #0xAC44, lsl #32)
    {0x749AA4, kOpened, 0x378200, 0xF2D58888},
    // Where the word here is another one than the mod's the registers differ, or the order
    // ---- JPatch 1.11, the first half of its settings
    // FixSkyMultitude: the pair -1.4 / 1.4 stands in .rodata, one reader (0x5CBC30, CClouds::RenderSkyPolys)
    {0x7630D8, kOpened, 0x23D758, 0xC1200000}, {0x6C3A04, 0x1E249003, 0x23D75C, 0x41200000}, {0x6C39F8, kNop, 0, 0},
    // FixCarsBacklightLightState
    {0x6B5288, 0x52800041, 0x6E99DC, 0x52800041}, {0x6B52E0, 0x52800041, 0x6E9A44, 0x52800041},
    // ClampObjectToStealDist
    {0x4EF9C4, 0x1E2E1000, 0x4AF6D0, 0x1E2E1001},
    // FixCountryRifleAim (the mod's NOP of two instructions, one by one)
    {0x653408, kNop, 0x6893B4, kNop}, {0x65340C, kNop, 0x6893B8, kNop}, {0x6539E0, 0x7103FF9F, 0x6899A4, 0x7103FEFF},
    // ColoredZoneNames
    {0x51D9D8, 0x39403102, 0x511FD4, 0x39403102}, {0x51D9DC, 0x39403503, 0x511FD8, 0x39403503},
    {0x51D9E0, 0x35000061, 0x511FDC, 0x35000061}, {0x51D9E4, 0x35000042, 0x511FE0, 0x35000042},
    // Fix210Crash: this build counts the difference in 64 bits already (0x758F60)
    {0x278E50, 0x8B090108, 0, 0}, {0x278E60, 0x8B090108, 0, 0}, {0x278E70, 0xAA0903E9, 0, 0},
    {0x278B90, 0xF9441308, 0, 0}, {0x278B94, 0xF9401A69, 0, 0}, {0x278B9C, 0xCB090101, 0, 0},
    // FixEnterVehicleTasks
    {0x4EF23C, kNop, 0x4AEE7C, kNop},
    // FixPedSpecInShaders
    {0x263810, 0x2A1703E8, 0x79A830, 0x2A1603E8},
    // ManualLandingGear: here the game asks IsJustPressed, the mod's button answers in IsReleased (PLT 0x7F4A90)
    {0x699A54, kNop, 0x6CCC4C, kNop}, {0x699A54, kNop, 0x6CCC54, 0x94049F8F},
    {0x699A70, 0x17FFFFFA, 0x6CCC68, 0x17FFFFFA},
    // BringBackBMXControls
    {0x68B330, 0x140000A2, 0x6BEC04, 0x140000A3},
    // BuffJetpackMaxHeight: the limit stands twice here
    {0x64B8D4, 0x52A86908, 0x6815E4, 0x52A86908}, {0x64B8D4, 0x52A86908, 0x681620, 0x52A86908},
    {0x64B8D8, 0x1E27010E, 0, 0},
    // FixVertexWeight: the function has no name here; "are the weights precise" has one answer now (b 7859F0)
    {0x25C278, 0x5280003B, 0x7859A8, 0x14000012}, {0x25C28C, kNop, 0, 0}, {0x25C290, 0x5280003B, 0, 0},
    // Re3_WetRoadsReflections
    {0x6C6774, 0xBD407BE2, 0x5CE990, 0xBC5AC3A2},
    // Re3_PedSpawnDeoptimize
    {0x4D6424, kNop, 0x4961E0, kNop},
    // FuzzySeek
    {0x339134, 0x52846C02, 0x35CB40, 0x52846C02}, {0x339404, 0x52846C02, 0x35CE34, 0x52846C02},
    // FixAudioPauseRestart: the two calls of the way out (GetSource... of the channel) and past the fade
    {0x46C068, 0xF9400660, 0x3778A4, 0xF9400660}, {0x46C06C, 0x97F6BFB5, 0x3778A8, 0x9411F80A},
    {0x46C070, 0x52800034, 0x3778AC, 0x14000014}, {0x46C074, 0x1400003C, 0, 0},
    // RadioBassEQ
    {0x367CA8, 0x52800021, 0x71AF2C, 0x52800021}, {0x367EB0, 0x52800021, 0x71B164, 0x52800021},
    // FixSwatRopeID
    {0x693AE0, 0x2A1403E0, 0x6C7B50, 0x0B140260}, {0x694498, 0x51000500, 0x6C84D4, 0x51000500},
    // FixStreamingDistScale
    {0x4BBB68, kNop, 0x471C80, kNop}, {0x4BBB70, 0x1E204002, 0x471C84, 0x0F03F602},
    // FixIngameRadioSilence: b 392C50
    {0x485FFC, 0x1400003D, 0x392BCC, 0x8B000273}, {0x485FFC, 0x1400003D, 0x392BD0, 0x14000020},
    {0x486038, 0x52800028, 0x392AAC, 0x52800028}, {0x48603C, 0x3900DE68, 0x392AB0, 0x3900DEC8},
    {0x486040, 0x14000019, 0x392AB4, 0x14000067},
    // Mixtape: written while the game starts, with tracks in the player's folder. This build still has a list of
    // tracks of its own, an empty one: its GetNextTrack is ChooseAdvertIndex(12) now, which the mod answers with one
    // of the player's tracks, and CAEStreamThread::Service takes them the way of the other stations. The row of the
    // menu has twelve stations here
    {0x47C9F8, 0x7103F93F, 0x388A34, 0x7103F93F}, {0x47F3AC, 0x7103F91F, 0x38B584, 0x7103F91F},
    {0x47F0E0, 0x7103F95F, 0x38B1F0, 0x7103F97F}, {0x47F0E0, 0x7103F95F, 0x3948E4, 0x52800181},
    {0x47F0E0, 0x7103F95F, 0x3948E8, 0x17FFDC60}, {0x47F0E0, 0x7103F95F, 0x393AD4, 0x2A1F03FA},
    {0x47F0E0, 0x7103F95F, 0x393AD8, 0x2A1F03E8}, {0x364628, 0xF10032FF, 0, 0}, {0x3646E0, 0x7100343F, 0, 0},
    // PCStyledMoney: the format is led to one with eight digits, "$%08d", put where nothing reads (gPainVoiceLookup):
    // the function the money is printed by has other arguments here than the mod's hook
    {0x37D4B8, kJumped, 0x87377C, 0x38302524}, {0x37D4B8, kJumped, 0x873780, 0x00000064},
    {0x37D4B8, kJumped, 0x35080C, 0xF0002902}, {0x37D4B8, kJumped, 0x350810, 0x911DF042},
    // AlwaysDrawWantedStars
    {0x37E174, kJumped, 0x351624, kNop},
    // NoVehicleFOVEffect
    {0x4A025C, kNop, 0x454628, kNop}, {0x4A02A4, kNop, 0x45466C, kNop}, {0x4A02C8, kNop, 0x454690, kNop},
    // AirBubblesFromJaw
    {0x6586E4, 0xF9411C08, 0x68E818, 0xB9423808}, {0x6586EC, 0xF9411808, 0x68E81C, 0xF9411809},
    // MIX_DuckAnyWeapon
    {0x6614E4, 0xB9401E88, 0x6978E0, 0xB9401E88}, {0x6614E8, 0x51007508, 0x6978E4, 0x51007508},
    {0x6614EC, 0x7100051F, 0x6978E8, 0x7100051F}, {0x6614F0, 0x540000E8, 0x6978EC, 0x540000E8},
    // FixCoronasStretching
    {0x6C6120, 0x1E204044, 0x5CE444, 0x1E2040C4},
    // FixSecondSiren
    {0x6B41E8, kNop, 0x6E87D0, kNop}, {0x6B4214, kNop, 0x6E8808, kNop},
    // DrawShadowsOnAllSurfaces
    {0x6DF67C, 0x52800033, 0x5E8A70, 0x52800034},
    // AllowCrouchWith1HP
    {0x660DC8, 0x1E2703E1, 0x69714C, 0x1E2703E0}, {0x660DD0, 0x5400022C, 0x697158, 0x540001CC},
    // FixGreenTextures
    {0x2418B8, kNop, 0x77633C, 0x14000008},
    // MuzzleFlashForLastBullet
    {0x5DFF28, kNop, 0x616E64, kNop},
    // InverseSwimmingDivingControl
    {0x6571F4, 0xD000072A, 0, 0}, {0x6571F8, 0xBD4E9D44, 0x68D218, 0x72A7B468},
    // FixAdjustableSizeLowering: 5.01 for 1.8, the upper half of the number
    {0x33D6E8, 0x1E229000, 0x352178, 0x72A81408}, {0x33D6E8, 0x1E229000, 0x35226C, 0x72A81408},
    {0x33D6E8, 0x1E229000, 0x35237C, 0x72A81408}, {0x33D6E8, 0x1E229000, 0x352460, 0x72A81408},
    {0x33F968, 0x1E229000, 0x3548B8, 0x72A81408}, {0x340B7C, 0x1E229000, 0x355AD4, 0x72A8141B},
    // FixPedConversation
    {0x3C6DFC, kNop, 0x3E4AA0, kNop},
    // CorrectPoliceScannerLocations: WESTP and ????, .rodata
    {0x74AC98, 0x54534557, 0x26083A, 0x54534557}, {0x74AC98, 0x54534557, 0x26083E, 0x00000050},
    {0x74AD40, 0x3F3F3F3F, 0x2608E2, 0x3F3F3F3F},
    // BuffDistForLightCoronas: 400 for 120, 50, 40, 150; the searchlight: 20 * 20 before s3 gets its 1.5
    {0x6C7A68, 0xF0000389, 0, 0}, {0x6C7A78, 0xBD4C1520, 0x23D9EC, 0x43C80000},
    {0x432DF8, 0xBD4C1508, 0x451CC0, 0x52A87908}, {0x6864C0, 0x900005AA, 0, 0},
    {0x6864E8, 0xBD4C1541, 0x6BA85C, 0x52A87908}, {0x686434, 0x900005AA, 0, 0},
    {0x68645C, 0xBD4C1541, 0x6BA7B8, 0x52A87908}, {0x67ADC0, 0x90000608, 0, 0},
    {0x67ADD0, 0xBD4C1503, 0x6AE4FC, 0x52A87908}, {0x67B0B4, 0xF00005E9, 0, 0},
    {0x67B0C8, 0xBD4C152B, 0x6AF828, 0x52A8791B}, {0x67C1AC, 0xD00005E8, 0, 0},
    {0x67C1B4, 0xBD4C1501, 0x6AFA58, 0x52A87908}, {0x695F18, 0x1E22100B, 0x6CA154, 0xFD0087E1},
    {0x695F3C, 0x1E204089, 0x6CA158, 0x1E230861}, {0x69601C, 0x1E2B0921, 0x6CA15C, 0x1E2F1003},
    // BackPolesLightShadow: "the lamp is lit" is in w25 here, which the function takes once more for a pointer: that
    // is read by x23 now and the flag stays for both calls of AddLight. A lamp that is not lit at this hour has no
    // flag: w25 = 0 instead of a check for the riots nobody reads
    {0x6C84EC, 0x2A1A03E3, 0x5D0CC8, 0x2A1903E3}, {0x6C8560, 0x2A1A03E3, 0x5D00EC, 0x2A1903E3},
    {0x6C8560, 0x2A1A03E3, 0x5D0BD4, 0x2A1903E3}, {0x6C8560, 0x2A1A03E3, 0x5D0C60, 0x2A1903E3},
    {0x6C8560, 0x2A1A03E3, 0x5D0A14, kNop}, {0x6C8560, 0x2A1A03E3, 0x5D0B98, kNop},
    {0x6C8560, 0x2A1A03E3, 0x5D0B9C, 0xBD401AE6}, {0x6C8560, 0x2A1A03E3, 0x5D0BC0, 0xBD401AE0},
    {0x6C8560, 0x2A1A03E3, 0x5D072C, 0x2A1F03F9},
    // BuffStaticShadowsCount: the loops go to 255 and 256; one of them counts in bytes (0x50 each)
    {0x6DDC3C, 0xF103F93F, 0x5E6EC0, 0x7103FD1F}, {0x6DDC5C, 0xF103F93F, 0x5E6F08, 0x7103FD1F},
    {0x6DDC7C, 0xF103F93F, 0x5E6E64, 0x7103FD1F}, {0x6DDC9C, 0xF103F93F, 0x5E6EE4, 0x7103FD1F},
    {0x6DDCBC, 0xF103F93F, 0x5E6F2C, 0x7103FD1F}, {0x6DDCE8, 0xF103F93F, 0x5E6E9C, 0x7103F91F},
    {0x6DDD74, 0xF103F93F, 0x5E6FC4, 0x7103F93F}, {0x6DE328, 0x7103F95F, 0x5E7600, 0x7103F95F},
    {0x6DE37C, 0x7103F95F, 0x5E769C, 0x7103F95F}, {0x6DE738, 0xF103F95F, 0x5E7B44, 0x7103F95F},
    {0x6DEA5C, 0xF103F93F, 0x5E7EB4, 0x7103F93F}, {0x6E2480, 0x7103F93F, 0x5EC1F8, 0x7103F91F},
    {0x6E24A4, 0x7103F93F, 0x5EC210, 0x7103F91F}, {0x6DD798, 0xF103FD1F, 0x5E6A00, 0xF140157F},
    {0x6DD7C4, 0x7103FD7F, 0x5E6AA4, 0xF104011F}, {0x6E024C, 0xF104025F, 0x5E92D8, 0xF10402DF},
    {0x6E0260, 0xF104029F, 0x5E922C, 0xF10402DF}, {0x6E1BB4, 0xF104011F, 0x5EB7B8, 0xF104011F},
    {0x6DD7D4, 0x7104017F, 0, 0},
    // FixRealTimeShadows
    {0x6DF748, kNop, 0x5E8B3C, kNop},
    // MoveShadowsToTheGround_NewHeight: 0.03 for 0.06
    {0x6DFCF8, 0x52A79EC9, 0x5E913C, 0x52800017}, {0x6DFD14, 0x1E27012D, 0x5E9154, 0x72A79ED7},
    {0x6E162C, 0x52A79ECE, 0x5EABF8, 0x5280000F}, {0x6E1738, 0x1E2701C1, 0x5EAC04, 0x72A79ECF},
    // HighFPSAimingWalkingFix: 0.015 for 0.1
    {0x5DF790, 0x90000AA9, 0x61668C, 0x529851E8}, {0x5DF794, 0xBD48D521, 0x616690, 0x72A78EA8},
    // FixHighFPSWaterCannons: 1.665 for the time step
    {0x6EF598, 0xD0000249, 0x5F9330, 0x5283D709}, {0x6EF59C, 0xBD4EF520, 0x5F933C, 0x72A7FAA9},
    {0x6EF5AC, kNop, 0x5F9370, 0x1E270120}, {0x6EF5AC, kNop, 0x5F938C, 0x1E270122},
    // IncreaseTailLightIntensity
    {0x6B503C, 0x52801E05, 0x6E979C, 0x52801E05},
    // FixRedMarkerUnplaceable: 360 for the left, the top and the bottom, 224 for the right; s4 is free there
    {0x368D20, 0xF0001E49, 0, 0}, {0x368D24, 0xBD48C920, 0x71C058, 0x52A87688},
    {0x368D24, 0xBD48C920, 0x71C05C, 0x1E270104}, {0x368D24, 0xBD48C920, 0x71C064, 0x1E241802},
    {0x368D54, 0x1E2D1863, 0x71C084, 0x52A86C09}, {0x368D24, 0xBD48C920, 0x71C0A0, kNop},
    {0x368D24, 0xBD48C920, 0x71C0A8, 0x1E241822}, {0x368D24, 0xBD48C920, 0x71C0C0, 0x52A8768A},
    // ReturnShootBtnForVehicles
    {0x7083EC, 0x52800021, 0x701A54, 0x52800021},
    // FixVehicleShadows
    {0x6DDEFC, kNop, 0x5E7158, kNop}, {0x6DDF04, kNop, 0x5E7160, kNop}, {0x6DE028, kNop, 0x5E72F8, kNop},
    // BiggerCarShadowsDistance: the limits stand squared here (320 * 320), the distance is their root
    {0x6DDFE0, 0x900002E9, 0x5E72A8, 0x52A8F909}, {0x6DDFE4, 0xBD418922, 0x5E72AC, 0x52A8F90A},
    {0x6DDFE8, 0x1E204041, 0x5E72CC, 0x1E21C021}, {0x6DDFE8, 0x1E204041, 0x5E72D8, kNop},
    // DrawCarShadowsClassicAtDist: beyond the limit the shadow drawn at once, with the distance of the best quality;
    // comes after the setting before it
    {0x6DDFFC, 0x5400220A, 0x5E72C8, 0x1E21C041}, {0x6DDFFC, 0x5400220A, 0x5E72CC, 0x54FFF905},
    // BiggerLightsCountOutside: three lights outside too: the search asks the area no more
    {0x6F621C, 0x52800075, 0x6009B4, 0x52800076}, {0x6F6220, kNop, 0x6009F0, 0x2A0903F8},
    // RLEDecompressCrashFix
    {0x2858CC, 0x11008114, 0x795884, 0x11008115},
    // FixNearClippingIssues
    {0x4D8664, 0x1E204120, 0x498678, 0x1E204120},
    // FixImpoundGarages
    {0x3B05BC, 0x97F9C489, 0x3CD548, 0x9410C166}, {0x3B0674, 0x97F9C45B, 0x3CD5FC, 0x9410C139},
    {0x3B07BC, 0x97F9C409, 0, 0},
    // BiggerMirrorsQuality
    {0x6E8EB4, 0x52810000, 0x5F34A8, 0x52810000}, {0x6E8EB8, 0x52808001, 0x5F34AC, 0x52808001},
    {0x6E8ED0, 0x52810000, 0x5F34C4, 0x52810000}, {0x6E8ED4, 0x52808001, 0x5F34C8, 0x52808001},
    // FixHighFPSTimer: 0.001 for 0.01
    {0x5045F4, 0xD00010AB, 0x4C4B2C, 0x52824DED}, {0x504600, 0xBD41E161, 0x4C4B38, 0x72A7506D},
    // SP_FixGangWarFriendlyBlips
    {0x3D0CEC, kNop, 0x3EEFBC, kNop},
    // FixGangWarTimersHighFPS
    {0x3D1B30, kNop, 0x3EFD70, kNop}, {0x3D1B34, kNop, 0x3EFD74, kNop},
    // AllowGangWarsWantedLvl
    {0x4DBB8C, kNop, 0x49BFC0, kNop}, {0x4DBB9C, kNop, 0x49BFD0, kNop}, {0x4DBBBC, kNop, 0, 0}, {0x4DBBCC, kNop, 0, 0},
    // FixWindowsCullingWithHeadlights
    {0x6B4B00, 0x52800021, 0x6E91D4, 0x52800021},
    // Skimmer20HandlingLittleFix
    {0x554EDC, 0x290D27E9, 0x552EAC, 0x290D27E9}, {0x554ED0, 0x52A7E68A, 0x552EA8, 0x52A7E688},
    // FixPlayerAimingTasks
    {0x41C8D8, kNop, 0x426604, kNop}, {0x5C3CAC, kNop, 0x5B8650, kNop}, {0x5C6F40, kNop, 0x5BBB60, kNop},
    {0x5C83D4, kNop, 0x5BD250, kNop}, {0x653478, kNop, 0x689398, kNop}, {0x653668, kNop, 0x6897F0, kNop},
    {0x654790, kNop, 0x689D74, kNop},
    // ---- JPatch 1.11, the second half of its settings
    // WaterColorFix; ExtendOpenTopVehicles
    {0x6BD1C4, kNop, 0x6F1844, kNop},
    {0x59C7B0, kNop, 0x58ED38, kNop},
    // DontBurnPlayerOnBurningBMX: ldr x0, [x22, #0x5a0] for the two instructions of each; DontGiveCarHealthFromBurningPed
    {0x4D3F04, 0x8B1B0388, 0x4940D8, kNop}, {0x4D3F08, 0xF942D100, 0x4940DC, 0xF942D2C0},
    {0x4D3F10, 0x8B1B0388, 0x4940E4, kNop}, {0x4D3F14, 0xF942D100, 0x4940E8, 0xF942D2C0},
    {0x4D3C40, kNop, 0x493910, kNop},
    // OptimiseTextureSearching: the two loops written out in the game give what HashString gives, in both builds; the mod's
    // HashString is taken by its slot
    {0x283D1C, 0x14000009, 0, 0}, {0x283D40, 0x97FE64F0, 0, 0}, {0x283D44, 0x2A0003FC, 0, 0}, {0x284478, 0x97FE6322, 0, 0},
    {0x28447C, 0x2A0003FB, 0, 0}, {0x284480, 0x14000008, 0, 0}, {0x2844AC, kNop, 0, 0},
    // SP_BilinearFilterForPlate; SP_DontEarlyCleanTheCar; SP_FixExplodedCarWheels; AllowMultipleWheelsBeExploded
    {0x6C8D2C, 0x52800048, 0x5D14EC, 0x52800048},
    {0x3D6A24, kNop, 0x3F393C, kNop},
    {0x690ED8, 0x1E221001, 0x6C4D44, 0x1E221001},
    {0x690EF0, kNop, 0x6C4D5C, kNop},
    // IncreasedRenderBuffer: 16 MB for 1 (mov w1, #0x1000000). The mod reads 2.10's instruction before it writes its own
    {0x266FC8, kOpened, 0x78C608, 0x52A02001},
    // GetCompositeMatrixFixPossibleCrash
    {0x470EF8, kNop, 0x37C970, kNop}, {0x470EFC, kNop, 0x37C974, kNop}, {0x470F00, kNop, 0x37C978, kNop},
    {0x470F04, kNop, 0x37C97C, kNop}, {0x470F08, kNop, 0x37C980, kNop}, {0x470F0C, kNop, 0x37C984, kNop},
    // BuffStreamingMem_CountMB: one store here for two
    {0x55774C, kNop, 0x555A08, kNop}, {0x55EE54, kNop, 0x55E870, kNop}, {0x55EE6C, kNop, 0, 0},
    // Re3_InGlassRenderedPlus1
    {0x6D14D4, 0x71007D3F, 0x5D97D0, 0x71007D3F},
    // LowerThreadsSleeping: RenderQueue::RunThread, ZIPFile::Open; the other two threads are not in this build
    {0x267C14, 0x52800100, 0x78D0B8, 0x52800100}, {0x31BB10, 0x52800100, 0x7D8B18, 0x52800100},
    {0x31BE98, 0x52800100, 0, 0}, {0x326BAC, 0x52800100, 0, 0},
    // FixRadarOutlineColor: mov w1 / w2 / w3, #0xff four times (CHud::DrawRadar)
    {0x51D450, 0x52801FE1, 0x511A9C, 0x52801FE1}, {0x51D454, 0x52801FE2, 0x511AA0, 0x52801FE2}, {0x51D468, 0x52801FE3, 0x511AB0, 0x52801FE3},
    {0x51D4A0, 0x52801FE1, 0x511AE8, 0x52801FE1}, {0x51D4A4, 0x52801FE2, 0x511AEC, 0x52801FE2}, {0x51D4A8, 0x52801FE3, 0x511AF0, 0x52801FE3},
    {0x51D4D4, 0x52801FE1, 0x511B24, 0x52801FE1}, {0x51D4D8, 0x52801FE2, 0x511B28, 0x52801FE2}, {0x51D4DC, 0x52801FE3, 0x511B2C, 0x52801FE3},
    {0x51D504, 0x52801FE1, 0x511B5C, 0x52801FE1}, {0x51D508, 0x52801FE2, 0x511B60, 0x52801FE2}, {0x51D50C, 0x52801FE3, 0x511B64, 0x52801FE3},
    // BikeFrontEnteringFix; EnableAnimatedTextures
    {0x61AE04, 0x1E2238A7, 0x650060, 0x1E2238A7},
    {0x25EE0C, kNop, 0x732110, kNop}, {0x25EDC8, kNop, 0x732104, kNop}, {0x25F424, kNop, 0x732804, kNop},
    // AllowJetpackWith1HP (fcmp s0, #0.0; b.gt); PlaneExplodeDisappearFix; FixVanRearDoorsEnterAnim (cmp w9, #0xd)
    {0x64AD50, 0x1E2703E8, 0x680A14, 0x1E202008}, {0x64AD58, 0x5400066C, 0x680A18, 0x5400060C},
    {0x69D784, kNop, 0x6D0C1C, kNop},
    {0x617E78, 0x7100351F, 0x64D058, 0x7100353F},
    // FixCJClonesSpawning; FixFadingInEntsRender; SP_FixFragileSecuricars
    {0x3EEDC0, 0x3100013F, 0x40D014, 0x3100013F}, {0x3EEDC4, 0x540025AD, 0x40D018, 0x540025ED},
    {0x4D8764, 0x5400004E, 0x49877C, 0x5400004E},
    {0x67237C, kNop, 0x6A517C, kNop},
    // SP_FixNitrousReverseRecharge (fmaxnm s3, s3, s4; fminnm s3, s3, s2)
    {0x6771CC, 0x1C5180A4, 0x6AA57C, 0x1E246863}, {0x6771D4, 0x1E233823, 0x6AA580, 0x1E227863}, {0x6771DC, 0x1E217863, 0, 0},
    // SP_FixVehicleDoubleExplosion; SP_FixDruggedGSFDialogue (mov x0, x1)
    {0x6A8450, kNop, 0x6DC048, kNop}, {0x419F10, kNop, 0x423AD4, kNop}, {0x610EC4, kNop, 0x646828, kNop},
    {0x5C7E64, 0xAA1303E0, 0x5BCC00, 0xAA0103E0},
    // CriminalsDontScreamWhenFlee (CEventHandler::ComputePedToFleeResponse); IdleCamera
    {0x451234, 0x2A1F03E2, 0x4F7D14, 0x2A1F03E2},
    {0x49EF10, kNop, 0x4531F4, kNop},
    // PCCamera_DriveSmoothingDelay; PCBoatsSteering; MouseVehicleSteering when it is off (the game's own instruction)
    {0x5FDD3C, kNop, 0x634830, kNop}, {0x5FDD60, kNop, 0x634850, kNop},
    {0x68DC08, kNop, 0x6C1728, kNop},
    {0x4A0C64, 0xD0001D68, 0, 0},
    // RemoveSocialClub: the club and the deletion of its account are not added to the menu; the usage reports are empty here
    {0x363458, 0x14000014, 0x716AD0, kNop}, {0x363458, 0x14000014, 0x716B04, kNop},
    {0x70ACCC, kNop, 0, 0}, {0x70ACDC, kNop, 0, 0}, {0x70AD00, kNop, 0, 0},
    // 1stPersonAimingWalking; MeleeLockOnAnyPed (b 5BAF9C); FixRhinoLights
    {0x4DCD6C, kNop, 0x49D0F8, kNop}, {0x4DCE00, kNop, 0x49D1CC, kNop}, {0x655334, 0x14000004, 0x68B280, 0x14000004},
    {0x654090, kNop, 0x689C8C, kNop}, {0x5C6430, 0x1400000B, 0x5BAF6C, 0x1400000C},
    {0x67C52C, kNop, 0x6AFE40, kNop}, {0x67B23C, kNop, 0x6AE58C, kNop},
    // SP_TwoPlayerModeFixes: the player asked about, not the one in focus (sub x9, x8, x11: his row of CWorld::Players)
    {0x5244A0, 0x2A1403E0, 0x51949C, 0x2A1403E0}, {0x4F04C8, 0x9BAC7D48, 0x4B0284, 0xCB0B0109},
    // SP_WeatherPedReplies: the eight topics (and w1, w0, #7)
    {0x3C7190, 0x12000801, 0x3E5398, 0x12000801},
    // FixTextureStreamingDebt: min(debt, 0) is kept, not an old debt when there is none (and w21, w21, w21, asr #31)
    {0x286028, kJumped, 0x7961EC, 0x0A957EB5},
    // FixSkippedBuildingReflection: a mesh without its texture yet puts the reflection away too (tbnz, b to 361058)
    {0x38BF18, 0x17FFFFEF, 0x36107C, 0x3707FEF4}, {0x38BF18, 0x17FFFFEF, 0x361084, 0x17FFFFF5},
    // FixShadowInWater; FixShadowEnteringVehicle
    {0x59C5A8, kNop, 0x58EB2C, kNop},
    {0x59C6FC, 0x34FFEC16, 0x58EC84, 0x34FFEC96},
    // FixWaterPhysics (cBuoyancy::ProcessBuoyancy): adrp x8; ldr s1, [x8, #0xfb4]: kWaterStep for CTimer::ms_fTimeStep
    {0x691E80, 0xB0000009, 0x6C5D38, 0xD0000DE8}, {0x691E84, 0xBD4B1522, 0x6C5D40, 0xBD4FB501}, {0x691E90, kNop, 0, 0},
    // What a mod writes while the game runs, there and back. SP_StreamingMemoryBug, round CClumpModelInfo::CreateInstance:
    // RtAnimInterpolatorSetCurrentAnim without the part of RunUVAnim
    {0x288500, 0x14000016, 0x7874C0, 0x14000010}, {0x288500, 0xF0002E29, 0x7874C0, 0x3600020A},
    // PCCamera: the camera stays where a finger left it for a while, then turns after the player as the game has it.
    // CCam::Process_FollowPed_SA, then Process_FollowCar_SA
    {0x4A2C1C, 0x1E20410C, 0x457448, 0xBD40970A}, {0x4A2C1C, 0x1E20296C, 0x457448, 0x1E20294A},
    {0x4A34C4, 0xBD408A61, 0x457D94, 0xBD408A81}, {0x4A34C4, 0xBD408A60, 0x457D94, 0xBD408A80},
    {0x4A34C8, 0xBD4093E0, 0x457D98, 0xBC5803A0}, {0x4A34C8, 0xBD4093E1, 0x457D98, 0xBC5803A1},
    {0x4A352C, 0xBD40030D, 0x457E0C, 0xBD40032D}, {0x4A352C, 0xBD405FED, 0x457E0C, 0xBD400320},
    {0x4A3548, 0x1E2C1000, 0x45772C, 0x1E2C100E}, {0x4A3548, 0x1E2A8921, 0x45772C, 0x1E21CC0E},
    {0x4A354C, 0x1E200960, 0x457E10, 0x1F0E3528}, {0x4A354C, 0x1E216800, 0x457E10, 0x1E2029C8},
    {0x4A063C, 0x1E204249, 0x4549DC, 0x1E20418E}, {0x4A063C, 0x1E212949, 0x4549DC, 0x1E2129CE},
    {0x4A0D80, 0x14000007, 0x4550D0, 0x14000009}, {0x4A0D80, 0x540000ED, 0x4550D0, 0x5400012D},
    {0x4A11B0, 0xBD408663, 0x45552C, 0x1F01080F}, {0x4A11B0, 0xBD4093E3, 0x45552C, 0x1F013C0F},
    {0x4A1208, 0x1E204101, 0x455588, 0x1E204121}, {0x4A1208, 0x1F012161, 0x455588, 0x1F012441},
    {0x4A12F4, 0x1F020400, 0x455530, 0x1E210800}, {0x4A12F4, 0x1E212960, 0x455530, 0xBD4023E0},
};
const size_t kWordCount = sizeof kWords / sizeof kWords[0];

const uint32_t kNothing[] = {
    0x3272FC,  // NvAPKInit is not in this build
    0x41A688,  // SP_FixMissionSoftlocks: LoadMissionScript is not in this build
    0x31DCFC,  // FixCheats: AND_KeyboardEvent is not in this build
    0x47CEF4, 0x47F688, 0x47F850, 0x47FBEC, 0x4805F8, 0x4807A4,  // NoRadioCuts: every check here goes through IsRemovedTrack, which the mod replaces
    0x85E0E8,  // Mixtape: the name of the 12th station in the menu's table is FEA_MP3 here already (0x853F58)
};
const size_t kNothingCount = sizeof kNothing / sizeof kNothing[0];

}  // namespace coop::amlcompat
