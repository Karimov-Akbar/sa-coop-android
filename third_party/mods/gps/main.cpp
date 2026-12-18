// ALTERED SOURCE (zlib licence, point 2): SA:COOP's port of GTA:SA GPS to GTA:SA 2.11.311 (libGame.so, 64-bit), not
// the original. The game's places are 2.11.311's (REA on libGame.so, E:/GTA COOP Docs/aml-mods-port.md) and checked
// before anything is changed (Fits211); 32-bit is not built. Changes are marked "SA:COOP".
#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>

#include "GTASA_STRUCTS_210.h"

#define MAX_NODE_POINTS         50000

#define GPS_LINE_R              235
#define GPS_LINE_G              212
#define GPS_LINE_B              0
#define GPS_LINE_A              255

MYMODCFG(net.dk22pac.rusjj.gps, GTA:SA GPS, 1.4.2, DK22Pac & JuniorDjjr & juicermv & RusJJ)
NEEDGAME(com.rockstargames.gtasa)

CVector2D g_vecUnderRadar(0.0, -1.05); // 0
CVector2D g_vecAboveRadar(0.0, 1.05); // 1
CVector2D g_vecLeftRadar(-1.05, 0.0); // 2
CVector2D g_vecRightRadar(1.05, 0.0); // 3
eFontAlignment g_nTextAlignment;

// Patched
// SA:COOP: hidden, for DoPathFind_Inject's ADRP
extern "C" __attribute__((visibility("hidden"))) CNodeAddress aNodesToBeCleared_NEW[MAX_NODE_POINTS];
CNodeAddress aNodesToBeCleared_NEW[MAX_NODE_POINTS];

// Savings
uintptr_t pGTASA;
void* hGTASA;
CNodeAddress resultNodes[MAX_NODE_POINTS];
CVector2D nodePoints[MAX_NODE_POINTS];
RwOpenGLVertex lineVerts[MAX_NODE_POINTS * 4] {0};
float gpsDistance;
CVector2D gpsDistanceTextPos;
CRect emptyRect, radarRect;
unsigned int gpsLineColor = RWRGBALONG(GPS_LINE_R, GPS_LINE_G, GPS_LINE_B, GPS_LINE_A);
unsigned int maxLoadedPathNodes;
float lineWidth = 3.5f, textOffset, textScale, flMenuMapScaling;
CVector2D vecTextOffset;
tRadarTrace* pRedMarkerBlip;
float NearScreenZ_Cache = -1;
float RecipNearClip_Cache = -1;

// Config
ConfigEntry* pCfgClosestMaxGPSDistance;
ConfigEntry* pCfgGPSMaxPathNodesLoaded;
ConfigEntry* pCfgGPSLineColorRGB;
ConfigEntry* pCfgGPSDrawDistance;
ConfigEntry* pCfgGPSDrawDistancePosition;
ConfigEntry* pCfgGPSDrawDistanceTextScale;
ConfigEntry* pCfgGPSDrawDistanceTextOffset;
ConfigEntry* pCfgGPSTextAlignment;
bool bAllowBMX, bAllowBoat, bAllowMission, bImperialUnits, bRespectLanesDirection, bDisableFarFromRoadText;

// Game Vars
RsGlobalType* RsGlobal;
tRadarTrace* pRadarTrace;
MobileMenu* gMobileMenu;
CPathFind* ThePaths;
ScriptHandle TargetBlip {0};
float* NearScreenZ;
float* RecipNearClip;
bool *m_UserPause, *m_CodePause;
CWidget** aWidgets;
CPickup* aPickUps;
uint32_t *m_snTimeInMilliseconds, *m_snPreviousTimeInMilliseconds;
bool *ExtraPathsNeeded;
CVector *ExtraPathPos;
uint8_t *ToBeStreamed;

// Game Funcs
CPlayerPed* (*FindPlayerPed)(int);
CVector& (*FindPlayerCoors)(CVector*, int);
float (*FindGroundZForCoord)(float, float);
int (*DoPathSearch)(CPathFind*, unsigned char, CVector, CNodeAddress, CVector, CNodeAddress*, short*, int, float*, float, CNodeAddress*, float, bool, CNodeAddress, bool, bool);
void (*TransformRadarPointToRealWorldSpace)(CVector2D& out, CVector2D const& in);
void (*TransformRealWorldPointToRadarSpace)(CVector2D& out, CVector2D const& in);
void (*TransformRadarPointToScreenSpace)(CVector2D& out, CVector2D const& in);
void (*LimitRadarPoint)(CVector2D& in);
void (*LimitToMap)(float*, float*);
void (*RwRenderStateSet)(RwRenderState, void*);
void (*RwIm2DRenderPrimitive)(RwPrimitiveType, RwOpenGLVertex*, int);
void (*SetScissorRect)(CRect&);
void (*ClearRadarBlip)(uint32_t);
bool (*IsOnAMission)();
CPed* (*GetPoolPed)(int);
CVehicle* (*GetPoolVeh)(int);
CObject* (*GetPoolObj)(int);
void (*RequestModel)(int, int);
void (*RemoveModel)(int);
void (*LoadAllRequestedModels)(bool);
void (*MarkRegionsForCoors)(CPathFind*, CVector, float);
void (*RequestCollision)(CVector*, int);

void (*FontSetOrientation)(unsigned char);
void (*FontSetColor)(CRGBA*);
void (*FontSetBackground)(unsigned char, unsigned char);
void (*FontSetWrapx)(float);
void (*FontSetStyle)(unsigned char);
void (*FontSetScale)(float);
void (*FontSetProportional)(unsigned char);
void (*FontSetDropShadowPosition)(char);
void (*FontSetEdge)(char);
void (*FontSetDropColor)(CRGBA*);
void (*FontPrintString)(float, float, unsigned short*);
void (*AsciiToGxtChar)(const char* txt, unsigned short* ret);
void (*RenderFontBuffer)(void);



inline bool IsRadarVisible()
{
    CWidget* radar = aWidgets[161];
    return (radar != NULL && radar->enabled);
}
inline uint8_t GetRadarVisibility()
{
    CWidget* radar = aWidgets[161];
    return (radar) ? radar->m_Color.a : 0;
}
inline bool IsGamePaused() { return *m_CodePause || *m_UserPause; };
inline bool IsRGBValue(int value) { return value >= 0 && value <= 255; }
void InitializeConfigValues()
{
    textOffset = (8.0f * (float)RsGlobal->maximumHeight) / 448.0f;
    textScale = (0.4f * ((float)RsGlobal->maximumWidth) / 640.0f) * pCfgGPSDrawDistanceTextScale->GetFloat();
    flMenuMapScaling = (float)RsGlobal->maximumHeight / 448.0f;

    if(sscanf(pCfgGPSDrawDistanceTextOffset->GetString(), "%f %f", &vecTextOffset.x, &vecTextOffset.y) != 2)
    {
        vecTextOffset.x = vecTextOffset.y = 0;
    }
}

RwUInt32 GetTraceColor(eBlipColour clr, bool friendly = false)
{
    switch(clr)
    {
        case BLIP_COLOUR_RED:
            return RWRGBALONG(127,   0,   0, 255);
        case BLIP_COLOUR_GREEN:
            return RWRGBALONG(  0, 127,   0, 255);
        case BLIP_COLOUR_BLUE:
            return RWRGBALONG(  0,   0, 127, 255);
        case BLIP_COLOUR_WHITE:
            return RWRGBALONG(127, 127, 127, 255);
        case BLIP_COLOUR_YELLOW:
            return RWRGBALONG(200, 200,   0, 255);
        case BLIP_COLOUR_PURPLE:
            return RWRGBALONG(127,   0, 127, 255);
        case BLIP_COLOUR_CYAN:
            return RWRGBALONG(  0, 127, 127, 255);
        case BLIP_COLOUR_THREAT:
            return friendly ? RWRGBALONG(0, 0, 127, 255) : RWRGBALONG(127, 0, 0, 255);
        case BLIP_COLOUR_DESTINATION:
            return RWRGBALONG(200, 200,   0, 255);
            
        default:
            CRGBA a((int)clr);
            return RWRGBALONG(a.r, a.g, a.b, 255);
    }
}

CRGBA rgbclr;
CRGBA& GetTraceTextColor(eBlipColour clr, bool friendly = false)
{
    switch(clr)
    {
        case BLIP_COLOUR_RED:
            return rgbclr = CRGBA(127,0,0,255);
        case BLIP_COLOUR_GREEN:
            return rgbclr = CRGBA(0,127,0,255);
        case BLIP_COLOUR_BLUE:
            return rgbclr = CRGBA(0,0,127,255);
        case BLIP_COLOUR_WHITE:
            return rgbclr = CRGBA(127,127,127,255);
        case BLIP_COLOUR_YELLOW:
            return rgbclr = CRGBA(200,200,0,255);
        case BLIP_COLOUR_PURPLE:
            return rgbclr = CRGBA(127,0,127,255);
        case BLIP_COLOUR_CYAN:
            return rgbclr = CRGBA(0,127,127,255);
        case BLIP_COLOUR_THREAT:
            return friendly ? rgbclr = CRGBA(0,0,127,255) : rgbclr = CRGBA(127,0,0,255);
        case BLIP_COLOUR_DESTINATION:
            return rgbclr = CRGBA(200,200,0,255);
            
        default:
            rgbclr = CRGBA((int)clr);
            rgbclr.a = 255;
            return rgbclr;
    }
}

void SetDistanceTextValues()
{
    CVector2D posn;
    TransformRadarPointToScreenSpace(posn, CVector2D(-1.0f, -1.0f));
    radarRect.left = posn.x + 2.0f;
    radarRect.bottom = posn.y - 2.0f;
    TransformRadarPointToScreenSpace(posn, CVector2D(1.0f, 1.0f));
    radarRect.right = posn.x - 2.0f;
    radarRect.top = posn.y + 2.0f;
            
    switch(pCfgGPSDrawDistancePosition->GetInt())
    {
        default:
        case 0: // Under
            g_nTextAlignment = ALIGN_CENTER;
            TransformRadarPointToScreenSpace(gpsDistanceTextPos, g_vecUnderRadar);
            gpsDistanceTextPos += vecTextOffset;
            gpsDistanceTextPos.y += textOffset;
            break;

        case 1: // Above
            g_nTextAlignment = ALIGN_CENTER;
            TransformRadarPointToScreenSpace(gpsDistanceTextPos, g_vecAboveRadar);
            gpsDistanceTextPos += vecTextOffset;
            gpsDistanceTextPos.y -= textOffset;
            break;

        case 2: // Left
            g_nTextAlignment = ALIGN_RIGHT;
            TransformRadarPointToScreenSpace(gpsDistanceTextPos, g_vecLeftRadar);
            gpsDistanceTextPos += vecTextOffset;
            gpsDistanceTextPos.x -= textOffset;
            break;

        case 3: // Right
            g_nTextAlignment = ALIGN_LEFT;
            TransformRadarPointToScreenSpace(gpsDistanceTextPos, g_vecRightRadar);
            gpsDistanceTextPos += vecTextOffset;
            gpsDistanceTextPos.x += textOffset;
            break;
            
        case 4: // Custom
            gpsDistanceTextPos = vecTextOffset;
            break;
    }

    int newAlign = pCfgGPSTextAlignment->GetInt();
    if(newAlign >= 0 && newAlign < 3)
    {
        g_nTextAlignment = (eFontAlignment)newAlign;
    }
}

inline void PreSetup2DVertexNearClip(RwOpenGLVertex &vertex, float nearClip)
{
    vertex.pos.z = nearClip;
}

inline void PreSetup2DVertexRecipClip(RwOpenGLVertex &vertex, float recipClip)
{
    vertex.rhw = recipClip;
}

inline void Setup2DVertex(RwOpenGLVertex &vertex, float x, float y, RwUInt32 color)
{
    vertex.pos.x = x;
    vertex.pos.y = y;
    vertex.color = color;
}

inline bool IsBMXNaviAllowed(CPlayerPed* player)
{
    return bAllowBMX ||
           (!bAllowBMX && player->m_pVehicle->m_nVehicleSubType != VEHICLE_TYPE_BMX);
}

inline bool IsInSupportedVehicle(CPlayerPed* player)
{
    return (player && 
            player->m_pVehicle &&
            player->m_PedFlags.bInVehicle &&
            player->m_pVehicle->m_nVehicleSubType != VEHICLE_TYPE_PLANE &&
            player->m_pVehicle->m_nVehicleSubType != VEHICLE_TYPE_HELI &&
            IsBMXNaviAllowed(player));
}

inline bool LaneDirectionRespected()
{
    return bRespectLanesDirection;
}

inline bool IsBoatNaviAllowed()
{
    return bAllowBoat;
}

char text[24];
unsigned short* textGxt = new unsigned short[0xFF];
DECL_HOOK(void, PreRenderEnd)
{
    PreRenderEnd();

    if(gpsDistance > 0.0f && !IsGamePaused() && IsRadarVisible())
    {
        static bool bInit = false;
        if(!bInit)
        {
            bInit = true;
            SetDistanceTextValues();
        }

        if(pCfgGPSDrawDistance->GetBool())
        {
            if(gpsDistance == 100000.0f)
            {
                if(bDisableFarFromRoadText) return;
                sprintf(text, "Far from the road!");
            }
            else
            {
                if(!bImperialUnits)
                {
                    if (gpsDistance >= 1000.0f) sprintf(text, "%.2fkm", 0.001f * gpsDistance);
                    else sprintf(text, "%dm", (int)gpsDistance);
                }
                else
                {
                    if (gpsDistance > 1609.344f) sprintf(text, "%.2fmil", (float)(0.000621371192237334 * (double)gpsDistance));
                    else sprintf(text, "%dyrd", (int)(gpsDistance * 1.094f));
                }
            }
            AsciiToGxtChar(text, textGxt);

            static CRGBA drawingColor;
            drawingColor = (!TargetBlip.m_nHandleIndex && pRedMarkerBlip) ? GetTraceTextColor(pRedMarkerBlip->m_nColour, pRedMarkerBlip->m_bFriendly) : rgbaWhite;
            if(!IsGamePaused()) drawingColor.a = GetRadarVisibility();

            FontSetOrientation(g_nTextAlignment);
            FontSetColor(&drawingColor);
            FontSetBackground(false, false);
            FontSetWrapx(500.0f);
            FontSetScale(textScale);
            FontSetStyle(FONT_SUBTITLES);
            FontSetProportional(true);
            FontSetDropShadowPosition(1);
            FontPrintString(gpsDistanceTextPos.x, gpsDistanceTextPos.y, textGxt);
            RenderFontBuffer();
        }
    }
    gpsDistance = 0;
}

// SA:COOP: Initialise3D(void*) returns what AppEventHandler checks (cmp w0, #0): it is passed back
DECL_HOOK(int, InitRenderWare, void* param)
{
    int ok = InitRenderWare(param);
    InitializeConfigValues();
    return ok;
}

short nodesCount = 0;
float trashVar;
void DoPathDraw(CVector to, RwUInt32 color, bool isTargetBlip = false, float* dist = NULL)
{
    CPlayerPed* player = FindPlayerPed(-1);
    if(!IsInSupportedVehicle(player)) return;
    
    bool isGamePaused = IsGamePaused(), bScissors = (!isGamePaused || !gMobileMenu->m_bDrawMenuMap);
    
    CVector& playerPos = player->GetPosition();
    DoPathSearch(ThePaths, LaneDirectionRespected() && player->m_pVehicle->m_nVehicleSubType != VEHICLE_TYPE_BOAT, playerPos, 
                 CNodeAddress(), to, resultNodes, &nodesCount, maxLoadedPathNodes, dist ? dist : &trashVar, 1000000.0f, NULL, 1000000.0f, false,
                 CNodeAddress(), false, player->m_pVehicle->m_nVehicleSubType == VEHICLE_TYPE_BOAT && IsBoatNaviAllowed());

    if(nodesCount > 0)
    {
        if(dist)
        {
            CPathNode* node = &ThePaths->pNodes[resultNodes[0].m_nAreaId][resultNodes[0].m_nNodeId];
            *dist += (node->GetPosition() - playerPos).Magnitude();
        }

        if(isTargetBlip && bScissors &&
           gpsDistance < pCfgClosestMaxGPSDistance->GetFloat())
        {
            ClearRadarBlip(TargetBlip.m_nHandleIndex);
            gMobileMenu->m_TargetBlipHandle.m_nHandleIndex = 0;
            TargetBlip.m_nHandleIndex = 0;
            return;
        }

        CPathNode* node;
        CVector2D nodePos;
        if (isGamePaused)
        {
            for (int i = 0; i < nodesCount; ++i)
            {
                node = &ThePaths->pNodes[resultNodes[i].m_nAreaId][resultNodes[i].m_nNodeId];
                nodePos = node->GetPosition2D();
                TransformRealWorldPointToRadarSpace(nodePos, nodePos);
                LimitRadarPoint(nodePos);
                TransformRadarPointToScreenSpace(nodePoints[i], nodePos);
                nodePoints[i] *= flMenuMapScaling;
            }
        }
        else
        {
            for (int i = 0; i < nodesCount; ++i)
            {
                node = &ThePaths->pNodes[resultNodes[i].m_nAreaId][resultNodes[i].m_nNodeId];
                nodePos = node->GetPosition2D();
                TransformRealWorldPointToRadarSpace(nodePos, nodePos);
                TransformRadarPointToScreenSpace(nodePoints[i], nodePos);
            }
        }

        if(IsRadarVisible() || isGamePaused)
        {
            if(*NearScreenZ != NearScreenZ_Cache)
            {
                NearScreenZ_Cache = *NearScreenZ;
                float nearScreen = NearScreenZ_Cache + 0.0001f;
                for(int i = 0; i < MAX_NODE_POINTS; ++i)
                {
                    PreSetup2DVertexNearClip(lineVerts[i], nearScreen);
                }
            }
            if(*RecipNearClip != RecipNearClip_Cache)
            {
                RecipNearClip_Cache = *RecipNearClip;
                float recipClip = RecipNearClip_Cache;
                for(int i = 0; i < MAX_NODE_POINTS; ++i)
                {
                    PreSetup2DVertexRecipClip(lineVerts[i], recipClip);
                }
            }

            if (bScissors) SetScissorRect(radarRect); // Scissors
            RwRenderStateSet(rwRENDERSTATETEXTURERASTER, NULL);

            unsigned int vertIndex = 0;
            --nodesCount;

            CVector2D point[4], shift[2], dir;
            float angle;
            if (isGamePaused)
            {
                float mp = gMobileMenu->m_fMapZoom - 140.0f;
                mp = clampint(140.0f, 960.0f, mp) / 960.0f + 0.4f;
                mp *= lineWidth;

                for (int i = 0; i < nodesCount; i++)
                {
                    dir = CVector2D::Diff(nodePoints[i + 1], nodePoints[i]);
                    angle = atan2(dir.y, dir.x);

                    sincosf(angle - 1.5707963f, &shift[0].y, &shift[0].x); shift[0] *= mp;
                    sincosf(angle + 1.5707963f, &shift[1].y, &shift[1].x); shift[1] *= mp;

                    Setup2DVertex(lineVerts[vertIndex], nodePoints[i].x + shift[0].x, nodePoints[i].y + shift[0].y, color);
                    Setup2DVertex(lineVerts[++vertIndex], nodePoints[i + 1].x + shift[0].x, nodePoints[i + 1].y + shift[0].y, color);
                    Setup2DVertex(lineVerts[++vertIndex], nodePoints[i].x + shift[1].x, nodePoints[i].y + shift[1].y, color);
                    Setup2DVertex(lineVerts[++vertIndex], nodePoints[i + 1].x + shift[1].x, nodePoints[i + 1].y + shift[1].y, color);
                    ++vertIndex;
                }
            }
            else
            {
                for (int i = 0; i < nodesCount; i++)
                {
                    dir = CVector2D::Diff(nodePoints[i + 1], nodePoints[i]);
                    angle = atan2(dir.y, dir.x);

                    sincosf(angle - 1.5707963f, &shift[0].y, &shift[0].x); shift[0] *= lineWidth;
                    sincosf(angle + 1.5707963f, &shift[1].y, &shift[1].x); shift[1] *= lineWidth;

                    Setup2DVertex(lineVerts[vertIndex], nodePoints[i].x + shift[0].x, nodePoints[i].y + shift[0].y, color);
                    Setup2DVertex(lineVerts[++vertIndex], nodePoints[i + 1].x + shift[0].x, nodePoints[i + 1].y + shift[0].y, color);
                    Setup2DVertex(lineVerts[++vertIndex], nodePoints[i].x + shift[1].x, nodePoints[i].y + shift[1].y, color);
                    Setup2DVertex(lineVerts[++vertIndex], nodePoints[i + 1].x + shift[1].x, nodePoints[i + 1].y + shift[1].y, color);
                    ++vertIndex;
                }
            }
            RwIm2DRenderPrimitive(rwPRIMTYPETRISTRIP, lineVerts, 4 * nodesCount);
            if (bScissors) SetScissorRect(emptyRect); // Scissors
        }
    }
}

DECL_HOOKv(PostRadarDraw, bool b)
{
    PostRadarDraw(b);

    if(gMobileMenu->m_TargetBlipHandle.m_nHandleIndex)
    {
        bool isGamePaused = IsGamePaused();
        if(TargetBlip.m_nHandleIndex != gMobileMenu->m_TargetBlipHandle.m_nHandleIndex && !isGamePaused && IsRadarVisible())
        {
            TargetBlip = gMobileMenu->m_TargetBlipHandle;
        }

        CVector& bpos = pRadarTrace[gMobileMenu->m_TargetBlipHandle.m_nId].m_vecWorldPosition;
        if(bpos.z == 0)
        {
            RequestCollision(&bpos, -1);
            LoadAllRequestedModels(false);
            bpos.z = FindGroundZForCoord(bpos.x, bpos.y) + 5.0f;
        }
        DoPathDraw(bpos, gpsLineColor, true, &gpsDistance);
    }
    else
    {
        TargetBlip.m_nHandleIndex = 0;
    }
        
    pRedMarkerBlip = NULL;
    if(bAllowMission && IsOnAMission())
    {
        CPlayerPed* player = FindPlayerPed(-1);
        unsigned char count = 0, maxi = 0;
        float distances[250], maxdist;
        tRadarTrace* traces[250];
            
        for(unsigned char i = 0; i < 250; ++i)
        {
            tRadarTrace& trace = pRadarTrace[i];
            if(trace.m_nBlipSprite == RADAR_SPRITE_NONE &&
               trace.m_nBlipDisplayFlag > 1)
            {
                if(trace.m_nColour == BLIP_COLOUR_DESTINATION)
                {
                    pRedMarkerBlip = &trace;
                    break;
                }
                traces[count] = &trace;
                distances[count] = DistanceBetweenPoints(player->GetPosition(), trace.m_vecWorldPosition);
                ++count;
            }
        }
            
        if(count > 0)
        {
            maxdist = distances[0];
            for(unsigned char i = 1; i < count; ++i)
            {
                if(distances[i] > maxdist)
                {
                    maxi = i;
                    maxdist = distances[i];
                }
            }
            pRedMarkerBlip = traces[maxi];
        }
                
        if(pRedMarkerBlip)
        {
            CEntity *handle;
            switch(pRedMarkerBlip->m_nBlipType)
            {
                case BLIP_CAR:
                    if((handle = GetPoolVeh(pRedMarkerBlip->m_nEntityHandle)) != NULL)
                        DoPathDraw(handle->GetPosition(), GetTraceColor(pRedMarkerBlip->m_nColour, pRedMarkerBlip->m_bFriendly), false, !TargetBlip.m_nHandleIndex ? &gpsDistance : NULL);
                    break;
                        
                case BLIP_CHAR:
                    if((handle = GetPoolPed(pRedMarkerBlip->m_nEntityHandle)) != NULL)
                        DoPathDraw(handle->GetPosition(), GetTraceColor(pRedMarkerBlip->m_nColour, pRedMarkerBlip->m_bFriendly), false, !TargetBlip.m_nHandleIndex ? &gpsDistance : NULL);
                    break;
                        
                case BLIP_OBJECT:
                    if((handle = GetPoolObj(pRedMarkerBlip->m_nEntityHandle)) != NULL)
                        DoPathDraw(handle->GetPosition(), GetTraceColor(pRedMarkerBlip->m_nColour, pRedMarkerBlip->m_bFriendly), false, !TargetBlip.m_nHandleIndex ? &gpsDistance : NULL);
                    break;
                    
                case BLIP_PICKUP:
                {
                    CPickup* p = &aPickUps[pRedMarkerBlip->m_ScriptHandle.m_nId];
                    DoPathDraw(UncompressLargeVector(p->m_vecPos), GetTraceColor(pRedMarkerBlip->m_nColour, pRedMarkerBlip->m_bFriendly), false, !TargetBlip.m_nHandleIndex ? &gpsDistance : NULL);
                    break;
                }
                        
                case BLIP_COORD:
                case BLIP_CONTACT_POINT:
                    DoPathDraw(pRedMarkerBlip->m_vecWorldPosition, GetTraceColor(pRedMarkerBlip->m_nColour, pRedMarkerBlip->m_bFriendly), false, !TargetBlip.m_nHandleIndex ? &gpsDistance : NULL);
                    break;
                    
                default:
                    break;
            }
        }
    }
}

DECL_HOOKv(LoadSceneForPathNodes, CPathFind* self, CVector center)
{
    memset(ToBeStreamed, 0, 64);
    CPlayerPed* player = FindPlayerPed(-1);

    if(player)
    {
        MarkRegionsForCoors(self, center, 4300.0f);
        MarkRegionsForCoors(self, player->GetPosition(), 4300.0f);
    }
    else
    {
        MarkRegionsForCoors(self, center, 4300.0f);
    }
    for(int i = 0; i < 64; ++i)
    {
        if(ToBeStreamed[i] != 0) RequestModel(25511 + i, STREAMING_NONE);
    }
}

static CVector mapcorner1 = { -3000.0f, -3000.0f, 20.0f };
static CVector mapcorner2 = { -3000.0f,  3000.0f, 20.0f };
static CVector mapcorner3 = {  3000.0f, -3000.0f, 20.0f };
static CVector mapcorner4 = {  3000.0f,  3000.0f, 20.0f };
DECL_HOOKv(UpdateStreaming, CPathFind *self, bool forceLoad)
{
    if(!forceLoad && !*ExtraPathsNeeded && (*m_snTimeInMilliseconds ^ *m_snPreviousTimeInMilliseconds) < 512) return;
    memset(ToBeStreamed, 0, 64);

    MarkRegionsForCoors(self, mapcorner1, 4300.0f);
    MarkRegionsForCoors(self, mapcorner2, 4300.0f);
    MarkRegionsForCoors(self, mapcorner3, 4300.0f);
    MarkRegionsForCoors(self, mapcorner4, 4300.0f);

    CPlayerPed* player = FindPlayerPed(-1);
    if(player) MarkRegionsForCoors(self, player->GetPosition(), 4300.0f);
    if(*ExtraPathsNeeded)
    {
        MarkRegionsForCoors(self, *ExtraPathPos, 4300.0f);
        *ExtraPathsNeeded = false;
    }
    for(int i = 0; i < 64; ++i)
    {
        if(ToBeStreamed[i] != 0)
        {
            if(self->pNodes[i] == NULL) RequestModel(25511 + i, STREAMING_KEEP_IN_MEMORY);
        }
        else if(self->pNodes[i] != NULL) RemoveModel(25511 + i);
    }
}

// SA:COOP: CPathFind::DoPathSearch of 2.11.311 (0x3F97D0) keeps the nodes to clear at 0x97D6E0 (5000 of them) and puts
// the first one there at 0x3F99F8 (str w2, [x10, #0x6e0]). Its loads of the array's address (adrp + add #0x6e0 at
// 0x3F9BC4, 0x3F9C50, 0x3F9DE4) become loads of a pointer to ours kept in the old array at 0x97D6E8 (no one writes it:
// the old array's only other store is that first node into its first entry). The first node goes into ours here: the 16
// bytes from 0x3F99DC (mov w8, #0x1488; ldur w2, [x9, #0x1a]; add x9, x23, x8; mov w8, #0x16c8; X16 is set only after
// them) run in this stub, which then stores w2. The limits 4999 (0x3F9BAC) and 4950 (0x3F9C2C) are movs of w11.
extern "C" __attribute__((visibility("hidden"))) uintptr_t DoPathFind_BackTo;
uintptr_t DoPathFind_BackTo;
__attribute__((naked)) void DoPathFind_Inject(void)
{
    asm volatile("mov w8, #0x1488\n"
                 "ldur w2, [x9, #0x1a]\n"
                 "add x9, x23, x8\n"
                 "mov w8, #0x16c8\n"
                 "adrp x16, aNodesToBeCleared_NEW\n"
                 "add x16, x16, :lo12:aNodesToBeCleared_NEW\n"
                 "str w2, [x16]\n"
                 "adrp x16, DoPathFind_BackTo\n"
                 "ldr x16, [x16, :lo12:DoPathFind_BackTo]\n"
                 "br x16\n");
}

// SA:COOP: the instructions of 2.11.311 this port changes, jumps over or hooks, each with the word it must find there
static const uint32_t kChecked211[][2] = {
    {0x3F99DC, 0x52829108}, {0x3F99E0, 0xB841A122}, {0x3F99E4, 0x8B0802E9}, {0x3F99E8, 0x5282D908}, // the stub's 16 bytes
    {0x3F99EC, 0x8B0B02F0}, // add x16, x23, x11: where the stub goes back
    {0x3F99F8, 0xB906E142}, // str w2, [x10, #0x6e0]: the first node into the old array
    {0x3F9BAC, 0x528270EB}, // mov w11, #0x1387 (4999)
    {0x3F9BC0, 0x90002C25}, {0x3F9BC4, 0x911B80A5}, // adrp x5, 0x97d000; add x5, x5, #0x6e0
    {0x3F9C2C, 0x52826ACB}, // mov w11, #0x1356 (4950)
    {0x3F9C4C, 0x90002C29}, {0x3F9C50, 0x911B8129}, // adrp x9, 0x97d000; add x9, x9, #0x6e0
    {0x3F9DE0, 0x90002C29}, {0x3F9DE4, 0x911B8129},
    {0x3B33C0, 0x94111D88}, // CStreaming::LoadScene: bl CPathFind::LoadSceneForPathNodes
};
static bool Fits211(uintptr_t lib)
{
    for(auto& site : kChecked211)
    {
        uint32_t word = *(uint32_t*)(lib + site[0]);
        if(word != site[1])
        {
            logger->Error("Not GTA:SA 2.11.311: 0x%X holds 0x%08X instead of 0x%08X", site[0], word, site[1]);
            return false;
        }
    }
    return true;
}

ON_MOD_LOAD()
{
    logger->SetTag("GPS AML");
    pGTASA = aml->GetLib("libGame.so"); // SA:COOP: 2.11.311
    hGTASA = aml->GetLibHandle("libGame.so");
    if(!pGTASA || !hGTASA || !Fits211(pGTASA)) return;

    pCfgClosestMaxGPSDistance = cfg->Bind("ClosestMaxGPSDistance", 40.0f);
    pCfgClosestMaxGPSDistance->Clamp(0.0f, 200.0f);

    pCfgGPSMaxPathNodesLoaded = cfg->Bind("GPSMaxPathNodesLoaded", 50000);
    pCfgGPSMaxPathNodesLoaded->Clamp(5000, MAX_NODE_POINTS);
    maxLoadedPathNodes = pCfgGPSMaxPathNodesLoaded->GetInt();
    delete pCfgGPSMaxPathNodesLoaded;
    
    pCfgGPSLineColorRGB = cfg->Bind("GPSLineColorRGB", STRINGIFY(GPS_LINE_R)" " STRINGIFY(GPS_LINE_G)" " STRINGIFY(GPS_LINE_B)" " STRINGIFY(GPS_LINE_A));
    lineWidth = cfg->GetFloat("GPSLineWidth", 4.0f);
    pCfgGPSDrawDistance = cfg->Bind("GPSDrawDistance", true);
    pCfgGPSDrawDistancePosition = cfg->Bind("GPSDrawDistancePos", 0); // 0 under, 1 above, 2 left, 3 right, 4 custom
    pCfgGPSDrawDistanceTextScale = cfg->Bind("GPSDrawDistanceTextScale", 1.0f);
    pCfgGPSDrawDistanceTextOffset = cfg->Bind("GPSDrawDistanceTextOffset", "0.0 0.0");
    pCfgGPSTextAlignment = cfg->Bind("GPSTextAlignment", "-1");
    bAllowBMX = cfg->GetBool("AllowBMX", false);
    bAllowBoat = cfg->GetBool("AllowBoatNavi", true);
    bAllowMission = cfg->GetBool("MissionRoutes", true);
    bImperialUnits = cfg->GetBool("UseImperialUnits", false); // People need this. https://github.com/juicermv/GTA-GPS-Redux/issues/13
    bRespectLanesDirection = cfg->GetBool("RespectLanesDirection", false);
    bDisableFarFromRoadText = cfg->GetBool("DisableFarFromRoadText", false);
    
    int r, g, b, a, sscanfed = sscanf(pCfgGPSLineColorRGB->GetString(), "%d %d %d %d", &r, &g, &b, &a);
    if(sscanfed == 4 && IsRGBValue(r) && IsRGBValue(g) && IsRGBValue(b) && IsRGBValue(a))
    {
        gpsLineColor = RWRGBALONG(r, g, b, a);
    }
    else if(sscanfed == 3 && IsRGBValue(r) && IsRGBValue(g) && IsRGBValue(b))
    {
        gpsLineColor = RWRGBALONG(r, g, b, 255);
    }
    else
    {
        pCfgGPSLineColorRGB->SetString(STRINGIFY(GPS_LINE_R)" " STRINGIFY(GPS_LINE_G)" " STRINGIFY(GPS_LINE_B)" " STRINGIFY(GPS_LINE_A));
        cfg->Save();
    }
    delete pCfgGPSLineColorRGB;
    
    cfg->Bind("Author", "", "About")->SetString("[-=KILL MAN=-]"); cfg->ClearLast();
    cfg->Bind("IdeasFrom", "", "About")->SetString("DK22Pac, JuniorDjjr, juicermv"); cfg->ClearLast();
    cfg->Bind("Discord", "", "About")->SetString("https://discord.gg/2MY7W39kBg"); cfg->ClearLast();
    cfg->Bind("GitHub", "", "About")->SetString("https://github.com/AndroidModLoader/GTASA_GPS"); cfg->ClearLast();
    cfg->Save();

    // Init

    for(int i = 0; i < maxLoadedPathNodes; ++i) *(uint32_t*)(&aNodesToBeCleared_NEW[i]) = 0xFFFFFFFF;

    // Hooks

    HOOKPLT(PreRenderEnd,                       pGTASA + 0x846640); // SA:COOP: CHud::Draw's slot
    HOOKPLT(InitRenderWare,                     pGTASA + 0x846730); // Initialise3D's slot
    HOOK(PostRadarDraw,                         aml->GetSym(hGTASA, "_ZN6CRadar20DrawRadarGangOverlayEb"));
    HOOKBLX(LoadSceneForPathNodes,              pGTASA + 0x3B33C0); // the call in CStreaming::LoadScene
    HOOK(UpdateStreaming,                       aml->GetSym(hGTASA, "_ZN9CPathFind15UpdateStreamingEb"));

    // Vars

    SET_TO(ThePaths,                            aml->GetSym(hGTASA, "ThePaths"));
    SET_TO(gMobileMenu,                         aml->GetSym(hGTASA, "gMobileMenu"));
    SET_TO(RsGlobal,                            aml->GetSym(hGTASA, "RsGlobal"));
    SET_TO(NearScreenZ,                         aml->GetSym(hGTASA, "_ZN9CSprite2d11NearScreenZE"));
    SET_TO(RecipNearClip,                       aml->GetSym(hGTASA, "_ZN9CSprite2d13RecipNearClipE"));
    SET_TO(pRadarTrace,                         aml->GetSym(hGTASA, "_ZN6CRadar13ms_RadarTraceE"));
    SET_TO(m_UserPause,                         aml->GetSym(hGTASA, "_ZN6CTimer11m_UserPauseE"));
    SET_TO(m_CodePause,                         aml->GetSym(hGTASA, "_ZN6CTimer11m_CodePauseE"));

    SET_TO(FindPlayerPed,                       aml->GetSym(hGTASA, "_Z13FindPlayerPedi"));
    SET_TO(FindPlayerCoors,                     aml->GetSym(hGTASA, "_Z15FindPlayerCoorsi"));
    SET_TO(FindGroundZForCoord,                 aml->GetSym(hGTASA, "_ZN6CWorld19FindGroundZForCoordEff"));
    SET_TO(DoPathSearch,                        aml->GetSym(hGTASA, "_ZN9CPathFind12DoPathSearchEh7CVector12CNodeAddressS0_PS1_PsiPffS2_fbS1_bb"));
    SET_TO(TransformRadarPointToRealWorldSpace, aml->GetSym(hGTASA, "_ZN6CRadar35TransformRadarPointToRealWorldSpaceER9CVector2DRKS0_"));
    SET_TO(TransformRealWorldPointToRadarSpace, aml->GetSym(hGTASA, "_ZN6CRadar35TransformRealWorldPointToRadarSpaceER9CVector2DRKS0_"));
    SET_TO(TransformRadarPointToScreenSpace,    aml->GetSym(hGTASA, "_ZN6CRadar32TransformRadarPointToScreenSpaceER9CVector2DRKS0_"));
    SET_TO(LimitRadarPoint,                     aml->GetSym(hGTASA, "_ZN6CRadar15LimitRadarPointER9CVector2D"));
    SET_TO(RwRenderStateSet,                    aml->GetSym(hGTASA, "_Z16RwRenderStateSet13RwRenderStatePv"));
    SET_TO(RwIm2DRenderPrimitive,               aml->GetSym(hGTASA, "_Z28RwIm2DRenderPrimitive_BUGFIX15RwPrimitiveTypeP14RwOpenGLVertexi"));
    SET_TO(SetScissorRect,                      aml->GetSym(hGTASA, "_ZN7CWidget10SetScissorER5CRect"));
    SET_TO(ClearRadarBlip,                      aml->GetSym(hGTASA, "_ZN6CRadar9ClearBlipEi"));
    SET_TO(FontSetOrientation,                  aml->GetSym(hGTASA, "_ZN5CFont14SetOrientationEh"));
    SET_TO(FontSetColor,                        aml->GetSym(hGTASA, "_ZN5CFont8SetColorE5CRGBA"));
    SET_TO(FontSetBackground,                   aml->GetSym(hGTASA, "_ZN5CFont13SetBackgroundEhh"));
    SET_TO(FontSetWrapx,                        aml->GetSym(hGTASA, "_ZN5CFont8SetWrapxEf"));
    SET_TO(FontSetStyle,                        aml->GetSym(hGTASA, "_ZN5CFont12SetFontStyleEh"));
    SET_TO(FontSetScale,                        aml->GetSym(hGTASA, "_ZN5CFont8SetScaleEf"));
    SET_TO(FontSetEdge,                         aml->GetSym(hGTASA, "_ZN5CFont7SetEdgeEa"));
    SET_TO(FontSetProportional,                 aml->GetSym(hGTASA, "_ZN5CFont15SetProportionalEh"));
    SET_TO(FontSetDropShadowPosition,           aml->GetSym(hGTASA, "_ZN5CFont21SetDropShadowPositionEa"));
    SET_TO(FontSetDropColor,                    aml->GetSym(hGTASA, "_ZN5CFont12SetDropColorE5CRGBA"));
    SET_TO(FontPrintString,                     aml->GetSym(hGTASA, "_ZN5CFont11PrintStringEffPs")); // SA:COOP: GxtChar is short in 2.11.311
    SET_TO(AsciiToGxtChar,                      aml->GetSym(hGTASA, "_Z14AsciiToGxtCharPKcPs"));
    SET_TO(RenderFontBuffer,                    aml->GetSym(hGTASA, "_ZN5CFont16RenderFontBufferEv"));
    SET_TO(IsOnAMission,                        aml->GetSym(hGTASA, "_ZN11CTheScripts18IsPlayerOnAMissionEv"));
    SET_TO(GetPoolPed,                          aml->GetSym(hGTASA, "_ZN6CPools6GetPedEi"));
    SET_TO(GetPoolVeh,                          aml->GetSym(hGTASA, "_ZN6CPools10GetVehicleEi"));
    SET_TO(GetPoolObj,                          aml->GetSym(hGTASA, "_ZN6CPools9GetObjectEi"));
    SET_TO(RequestModel,                        aml->GetSym(hGTASA, "_ZN10CStreaming12RequestModelEii"));
    SET_TO(RemoveModel,                         aml->GetSym(hGTASA, "_ZN10CStreaming11RemoveModelEi"));
    SET_TO(LoadAllRequestedModels,              aml->GetSym(hGTASA, "_ZN10CStreaming22LoadAllRequestedModelsEb"));
    SET_TO(MarkRegionsForCoors,                 aml->GetSym(hGTASA, "_ZN9CPathFind19MarkRegionsForCoorsE7CVectorf"));
    SET_TO(RequestCollision,                    aml->GetSym(hGTASA, "_ZN9CColStore16RequestCollisionERK7CVectori"));

    // SA:COOP: the widgets through their GOT slot (SAUtils may have put its own array there), the rest by name;
    // CPathFind::SetPathsNeededAtPosition writes the position to 0x982604 and the flag to 0x982610
    SET_TO(aWidgets,                            *(void**)(pGTASA + 0x837348));
    SET_TO(aPickUps,                            aml->GetSym(hGTASA, "_ZN8CPickups8aPickUpsE"));
    SET_TO(ExtraPathsNeeded,                    pGTASA + 0x982610);
    SET_TO(ExtraPathPos,                        pGTASA + 0x982604);
    SET_TO(ToBeStreamed,                        aml->GetSym(hGTASA, "ToBeStreamed"));
    SET_TO(m_snTimeInMilliseconds,              aml->GetSym(hGTASA, "_ZN6CTimer22m_snTimeInMillisecondsE"));
    SET_TO(m_snPreviousTimeInMilliseconds,      aml->GetSym(hGTASA, "_ZN6CTimer30m_snPreviousTimeInMillisecondsE"));

    // Patches

    // SA:COOP: 2.11.311's places, see DoPathFind_Inject
    *(uintptr_t*)(pGTASA + 0x97D6E8) = (uintptr_t)&aNodesToBeCleared_NEW[0];
    aml->Write32(pGTASA + 0x3F9BC4, 0xF94374A5); // ldr x5, [x5, #0x6e8]
    aml->Write32(pGTASA + 0x3F9C50, 0xF9437529); // ldr x9, [x9, #0x6e8]
    aml->Write32(pGTASA + 0x3F9DE4, 0xF9437529);
    DoPathFind_BackTo = pGTASA + 0x3F99EC;
    aml->Redirect(pGTASA + 0x3F99DC, (uintptr_t)DoPathFind_Inject);
    aml->Write32(pGTASA + 0x3F9BAC, sacoop_a64::Movz(11, maxLoadedPathNodes - 1, 0, false)); // 4999 -> maxLoadedPathNodes-1
    aml->Write32(pGTASA + 0x3F9C2C, sacoop_a64::Movz(11, maxLoadedPathNodes - 50, 0, false)); // 4950 -> maxLoadedPathNodes-50

}