#pragma once
/*
 * Zelda Classic 2.10's numbers: its enums and #defines, as zdefs.h,
 * zelda.h, link.h and zcdata.h have them (ZC's own names, so that the
 * code ported from it reads as it did), and its enemies' data (defdata.h's
 * default_guys: 2.10 quests don't have their own).  The directions are
 * zc210_int.h's UP, DOWN, LEFT, RIGHT and the diagonals here; Link's
 * actions are LA_* there.
 */
#include <stdint.h>

#define DAMAGE_MULTIPLIER 2


// lvlitems flags
#define liTRIFORCE      1
#define liMAP           2
#define liCOMPASS       4
#define liBOSS          8
#define liBOSSKEY       16


// door codes        meaning: type | shows on subscreen map
//                       bit: 4321    0
#define dWALL           0                                   // 0000    0
#define dOPEN           1                                   // 0000    1
#define dLOCKED         2                                   // 0001    0
#define dUNLOCKED       3                                   // 0001    1
#define dSHUTTER        4                                   // 0010    0
#define dBOMB           6                                   // 0011    0
#define dBOMBED         7                                   // 0011    1
#define dWALK           8                                   // 0100    0

#define dBOSS           10                                  // 0101    0
#define dOPENBOSS       11                                  // 0101    1

#define dOPENSHUTTER    12 // special case (don't show on map) 0110    0
#define d1WAYSHUTTER    14 // never opens                      0111    0

// screen flags
#define fSHUTTERS       1
#define fITEM           2
#define fDARK           4
#define fROAR           8
#define fWHISTLE        16
#define fLADDER         32
#define fMAZE           64
#define fSEA            128

// flags2
#define wfUP            1
#define wfDOWN          2
#define wfLEFT          4
#define wfRIGHT         8
#define fSECRET         16    // play "secret" sfx upon entering this screen
#define fVADER          32    // play "vader" sfx instead of "roar" sfx
#define fFLOATTRAPS     64
#define fCLEARSECRET    128   // clear all enemies to trigger secret entrance

// flags3
#define fHOLDITEM         1
#define fDODONGO          2   // play dodongo sfx instead of roar sfx
#define fINVISROOM        4
#define fINVISLINK        8
#define fNOSUBSCR         16
#define fIWARPFULLSCREEN  32  // instawarps affect all sprites
#define fNOSECRETSOUND    64  // never play secret sound on this screen
#define fENEMIESRETURN    128 // enemies always return

//flags4
#define fOVERHEADTEXT     1
#define fITEMWARP         2

// enemy flags
#define efZORA          1
#define efTRAP4         2
#define efTRAP2         4
#define efROCKS         8
#define efFIREBALLS     16
#define efLEADER        32
#define efCARRYITEM     64
#define efBOSS          128

// item "pick up" flags
#define ipBIGRANGE      1     // Collision rectangle is large
#define ipHOLDUP        2     // Link holds up item when he gets it
#define ipONETIME       4     // Getting this item sets the map flag
#define ipDUMMY         8     // Dummy item.  Can't get this.
#define ipCHECK         16    // Check restrictions (money in a shop, etc.)
#define ipMONEY         32    // This item causes money loss (bomb upgrade, swindle room, etc.)
#define ipFADE          64    // Blinks if fadeclk>0
#define ipENEMY         128   // Enemy is carrying it around
#define ipTIMER         256   // Disappears after a while
#define ipBIGTRI        512   // Large collision rectangle (used for large triforce)
#define ipNODRAW        1024  // Don't draw this (for underwater items)
#define ipTMPFLASH      2048  // not used (delete this?)

enum
{
   wtCAVE, wtPASS, wtEXIT, wtSCROLL, wtIWARP, wtIWARPBLK, wtIWARPOPEN,
   wtIWARPZAP, wtIWARPWAVE, wtNOWARP, wtWHISTLE, wtMAX
};

// sprite palettes
enum
{
   spAQUA, spGLEEOK, spDIG, spGANON, spBROWN, spPILE, spBLUE, spRED,
   spGOLD, spICON1, spICON2, spICON3, spICON4, spGLEEOKF, spFROZEN
};

// dmap flags
#define dmfCONTINUE      128
#define dmfTYPE          127

// map flags
enum
{
   mfNONE, mfPUSHUD, mfPUSH4, mfWHISTLE, mfBCANDLE, mfARROW, mfBOMB, mfFAIRY,
   mfRAFT, mfARMOS_SECRET, mfARMOS_ITEM, mfSBOMB, mfRAFT_BRANCH, mfDIVE_ITEM,
   mfNONAME, mfZELDA,
   mfSECRETS01, mfSECRETS02, mfSECRETS03, mfSECRETS04,       /*16*/
   mfSECRETS05, mfSECRETS06, mfSECRETS07, mfSECRETS08,
   mfSECRETS09, mfSECRETS10, mfSECRETS11, mfSECRETS12,
   mfSECRETS13, mfSECRETS14, mfSECRETS15, mfSECRETS16,
   mfTRAP_H, mfTRAP_V, mfTRAP_4, mfTRAP_LR, mfTRAP_UD,       /*32*/
   mfENEMY0, mfENEMY1, mfENEMY2, mfENEMY3, mfENEMY4,         /*37*/
   mfENEMY5, mfENEMY6, mfENEMY7, mfENEMY8, mfENEMY9,
   mfPUSHLR, mfPUSHU, mfPUSHD, mfPUSHL, mfPUSHR,
   mfPUSHUDNS, mfPUSHLRNS, mfPUSH4NS, mfPUSHUNS,
   mfPUSHDNS, mfPUSHLNS, mfPUSHRNS, mfPUSHUDINS,
   mfPUSHLRINS, mfPUSH4INS, mfPUSHUINS,
   mfPUSHDINS, mfPUSHLINS, mfPUSHRINS,
   mfBLOCKTRIGGER, mfNOBLOCKS, mfBRANG, mfMBRANG,
   mfFBRANG, mfSARROW, mfGARROW, mfRCANDLE, mfWANDFIRE, mfDINSFIRE,
   mfWANDMAGIC, mfREFMAGIC, mfREFFIREBALL, mfSWORD, mfWSWORD,
   mfMSWORD, mfXSWORD, mfSWORDBEAM, mfWSWORDBEAM, mfMSWORDBEAM,
   mfXSWORDBEAM, mfHOOKSHOT, mfWAND, mfHAMMER, mfSTRIKE, mfMAX, mfPUSHED
};

// combo types
enum
{
   cNONE, cSTAIR, cCAVE, cWATER, cARMOS, cGRAVE, cDOCK,
   cUNDEF, cPUSH_WAIT, cPUSH_HEAVY, cPUSH_HW, cL_STATUE, cR_STATUE,
   cWALKSLOW, cCVUP, cCVDOWN, cCVLEFT, cCVRIGHT, cSWIMWARP, cDIVEWARP,
   cLADDERHOOKSHOT, cTRIGNOFLAG, cTRIGFLAG, cZELDA, cSLASH, cSLASHITEM,
   cPUSH_HEAVY2, cPUSH_HW2, cPOUND, cHSGRAB, cHSBRIDGE, cDAMAGE1,
   cDAMAGE2, cDAMAGE3, cDAMAGE4, cC_STATUE, cTRAP_H, cTRAP_V, cTRAP_4,
   cTRAP_LR, cTRAP_UD, cPIT, cHOOKSHOTONLY, cOVERHEAD, cNOFLYZONE, cMIRROR,
   cMIRRORSLASH, cMIRRORBACKSLASH, cMAGICPRISM, cMAGICPRISM4,
   cMAGICSPONGE, cCAVE2, cEYEBALL_A, cEYEBALL_B, cNOJUMPZONE, cBUSH,
   cFLOWERS, cTALLGRASS, cSHALLOWWATER, cLOCKBLOCK, cLOCKBLOCK2,
   cBOSSLOCKBLOCK, cBOSSLOCKBLOCK2, cLADDERONLY, cBSGRAVE, cMAX
};

#define QUESTRULES_SIZE 20

// "quest rules" flags (bit numbers in bit string)
enum
{
   qr_SOLIDBLK, qr_NOTMPNORET, qr_ALWAYSRET, qr_MEANTRAPS,
   qr_BSZELDA, qr_FADE, qr_FADECS5, qr_FASTDNGN,

   qr_NOLEVEL3FIX, qr_COOLSCROLL, qr_999R, qr_4TRI,
   qr_24HC, qr_FASTFILL, qr_VIEWMAP, qr_3TRI,

   qr_TIME, qr_FREEFORM, qr_KILLALL, qr_NOFLICKER,
   qr_CONTFULL, qr_RLFIX, qr_LENSHINTS, qr_LINKDUNGEONPOSFIX,

   qr_HOLDITEMANIMATION, qr_HESITANTPUSHBLOCKS, qr_HIDECARRIEDITEMS, 
   qr_SASPARKLES, qr_GASPARKLES, qr_MBSPARKLES, qr_FBSPARKLES, qr_NOFLASHDEATH,

   qr_KEEPOLDITEMS, qr_FIREPROOFLINK, qr_OUCHBOMBS, qr_NOCLOCKS,
   qr_TEMPCLOCKS, qr_BRKBLSHLDS, qr_BRKNSHLDTILES, qr_MEANPLACEDTRAPS,

   qr_PHANTOMPLACEDTRAPS, qr_ALLOWFASTMSG, qr_LINKEDCOMBOS, qr_NOGUYFIRES,
   qr_HEARTRINGFIX, qr_NOHEARTRING, qr_DODONGOCOLORFIX, qr_SWORDWANDFLIPFIX,

   qr_ENABLEMAGIC, qr_MAGICWAND, qr_MAGICCANDLE, qr_MAGICBOOTS,
   qr_NONBUBBLEMEDICINE, qr_NONBUBBLEFAIRIES, qr_NONBUBBLETRIFORCE, 
   qr_NEWENEMYTILES,

   qr_NOROPE2FLASH, qr_NOBUBBLEFLASH, qr_GHINI2BLINK, qr_WPNANIMFIX,
   qr_PHANTOMGHINI2, qr_Z3BRANG_HSHOT, qr_NOITEMMELEE, qr_SHADOWS,

   qr_TRANSSHADOWS, qr_QUICKSWORD, qr_BOMBHOLDFIX, qr_FULLLTM,
   qr_NOPOTIONCOMBINE, qr_LINKFLICKER, qr_SHADOWSFLICKER, qr_WALLFLIERS,

   qr_NOBOMBPALFLASH, qr_TRANSLUCENTNAYRUSLOVESHIELD, qr_FLICKERINGNAYRUSLOVESHIELD, 
   qr_TRANSLUCENTNAYRUSLOVEROCKET, qr_FLICKERINGNAYRUSLOVEROCKET, 
   qr_NOSCROLLCONTINUE, qr_OLDTRIBBLES,

   qr_MAX
};

// room types
enum
{
   rNONE, rSP_ITEM, rINFO, rMONEY, rGAMBLE, rREPAIR, rRP_HC, rGRUMBLE,
   rTRIFORCE, rP_SHOP, rSHOP, rBOMBS, rSWINDLE, r10RUPIES, rWARP,
   rGANON, rZELDA, rITEMPOND, rMUPGRADE, rLEARNSLASH,
   rMAX
};

// directions
enum { L_UP = 4, R_UP, L_DOWN, R_DOWN };

// refill stuff
enum {REFILL_LIFE, REFILL_MAGIC, REFILL_ALL};
enum {REFILL_POTION, REFILL_FAIRY, REFILL_TRIFORCE};

// magic rates
#define LENSDRAINAMOUNT          2
#define LENSDRAINSPEED           1
#define WANDDRAINAMOUNT          8
#define CANDLEDRAINAMOUNT        4
#define DINSFIREDRAINAMOUNT     32
#define FARORESWINDDRAINAMOUNT  32
#define NAYRUSLOVEDRAINAMOUNT   64
#define BOOTSDRAINAMOUNT         1
#define BOOTSDRAINSPEED          1

//other
#define MAXDRUNKCLOCK 500

enum
{
   dBUSHLEAVES, dFLOWERCLIPPINGS, dGRASSCLIPPINGS, dHAMMERSMACK,
   dTALLGRASS, dRIPPLES, dNAYRUSLOVESHIELD, dMAXDECORATIONS
};

// items
enum  // value matters because of current quest file data
{
   iRupy, i5Rupies, iHeart, iBombs, iClock,
   iSword, iWSword, iMSword, iShield, iKey,
   iBCandle, iRCandle, iLetter, iArrow, iSArrow,             /*10*/
   iBow, iBait, iBRing, iRRing, iBracelet,
   iTriforce, iMap, iCompass, iBrang, iMBrang,               /*20*/
   iWand, iRaft, iLadder, iHeartC, iBPotion,
   iRPotion, iWhistle, iBook, iMKey, iFairyMoving,           /*30*/
   iFBrang, iXSword, iMShield, i20Rupies, i50Rupies,
   i200Rupies, iWallet500, iWallet999, iPile, iBigTri,       /*40*/
   iSelect, iMisc1, iMisc2, iSBomb, iHCPiece,
   iAmulet, iFlippers, iHookshot, iLens, iHammer,            /*50*/
   iBoots, iL2Bracelet, iGArrow, iMagicC, iSMagic,
   iLMagic, iGRing, iKillAll, iL2Amulet, iDinsFire,          /*60*/
   iFaroresWind, iNayrusLove, iBossKey, iBow2, iFairyStill, iMax
};

// item sets
enum
{
   isNONE, isDEFAULT, isBOMBS, isMONEY, isLIFE, isBOMB100, isSBOMB100,
   isMAGIC, isMAGICBOMBS, isMAGICMONEY, isMAGICLIFE, isMAGIC2
};

// weapons (in qst data)
enum
{
   wSWORD, wWSWORD, wMSWORD, wXSWORD, wBRANG, wMBRANG, wFBRANG, wBOMB,
   wSBOMB, wBOOM, wARROW, wSARROW, wFIRE, wWIND, wBAIT, wWAND, wMAGIC,
   ewFIREBALL, ewROCK, ewARROW, ewSWORD, ewMAGIC, iwSpawn, iwDeath, iwSwim,
   wHAMMER, wHSHEAD, wHSCHAIN_H, wHSHANDLE, wSSPARKLE, wGSPARKLE,
   wMSPARKLE, wFSPARKLE, iwHammerSmack, wGARROW, ewFLAME, ewWIND, iwMMeter,
   wDINSFIRE1A, wDINSFIRE1B, wDINSFIRES1A, wDINSFIRES1B, wHSCHAIN_V,
   iwMore, iwBossMarker, iwLinkSlash, wSWORDSLASH, wWSWORDSLASH,
   wMSWORDSLASH, wXSWORDSLASH, iwShadow, iwLargeShadow, iwBushLeaves,
   iwFlowerClippings, iwGrassClippings, iwTallGrass, iwRipples, iwNPCs,
   wNAYRUSLOVE1A, wNAYRUSLOVE1B, wNAYRUSLOVES1A, wNAYRUSLOVES1B,
   wNAYRUSLOVE2A, wNAYRUSLOVE2B, wNAYRUSLOVES2A, wNAYRUSLOVES2B,
   iwNayrusLoveShieldFront, iwNayrusLoveShieldBack, wMAX
};

// weapon types in game engine
enum
{
   wNone, wSword, wBeam, wBrang, wBomb, wSBomb, wLitBomb, wLitSBomb, wArrow,
   wFire, wWhistle, wBait, wWand, wMagic, wCatching, wWind, wRefMagic, wRefFireball,
   wEnemyWeapons,
   ewFireball, ewArrow, ewBrang, ewSword, ewRock, ewMagic, wHammer, wHookshot,
   wHSHandle, wHSChain, wSSparkle, wGSparkle, wMSparkle, wFSparkle,
   wSmack, wGArrow, ewFlame, ewWind, wPhantom
};

// phantom weapon types
enum
{
   pDINSFIREROCKET, pDINSFIREROCKETRETURN, pDINSFIREROCKETTRAIL,
   pDINSFIREROCKETTRAILRETURN, pMESSAGEMORE, pNAYRUSLOVEROCKET1,
   pNAYRUSLOVEROCKETRETURN1, pNAYRUSLOVEROCKETTRAIL1,
   pNAYRUSLOVEROCKETTRAILRETURN1, pNAYRUSLOVEROCKET2, pNAYRUSLOVEROCKETRETURN2,
   pNAYRUSLOVEROCKETTRAIL2, pNAYRUSLOVEROCKETTRAILRETURN2
};

enum
{
   gABEI = 1, gAMA, gDUDE, gMOBLIN, gFIRE,
   gFAIRY, gGORIYA, gZELDA, gDABEI,

   eROCTO1 = 10, eBOCTO1, eROCTO2, eBOCTO2, eRTEK,
   eBTEK, eRLEV, eBLEV, eRMOBLIN, eBMOBLIN,
   eRLYNEL, eBLYNEL, ePEAHAT, eZORA, eROCK,                    /*20*/
   eGHINI1, eGHINI2, eARMOS,

   eKEESE1, eKEESE2,
   eKEESE3, eSTALFOS, eGEL, eZOL, eROPE,                       /*30*/
   eRGORIYA, eBGORIYA, eTRAP, eWALLM, eRDKNUT,
   eBDKNUT, eBUBBLE, eVIRE, eLIKE, eGIBDO,                     /*40*/
   ePOLSV, eRWIZ, eBWIZ,

   eRAQUAM, eMOLDORM,
   eDODONGO, eMANHAN, eGLEEOK1, eGLEEOK2, eGLEEOK3, eGLEEOK4,  /*50*/
   eDIG1, eDIG3, eDIGPUP1, eDIGPUP2, eDIGPUP3, eDIGPUP4,
   eRGOHMA, eBGOHMA, eRCENT,
   eBCENT, ePATRA1, ePATRA2, eGANON,                           /*60*/
   eSTALFOS2,
   eROPE2, eRBUBBLE, eBBUBBLE, eFBALL, eITEMFAIRY,
   eFIRE, eCOCTO, eDKNIGHT, eGELTRIB, eZOLTRIB,                /*70*/
   eKEESETRIB, eVIRETRIB, eSDKNUT, eLAQUAM, eMANHAN2,
   eTRAP_H, eTRAP_V, eTRAP_LR, eTRAP_UD, eFWIZ,                /*80*/
   eWWIZ, eCEILINGM, eFLOORM, ePATRABS, ePATRAL2,
   /*90*/
   ePATRAL3, eBAT, eBATROBE, eBATROBEKING, eGLEEOK1F, eGLEEOK2F,
   eGLEEOK3F, eGLEEOK4F, eMWIZ, eDODONGOBS, eDODONGOF, eTRIGGER,
   eIBUBBLE, eRIBUBBLE, eBIBUBBLE, eSTALFOS3, eGOHMA3, eGOHMA4,
   eNPCSTAND1, eNPCSTAND2, eNPCSTAND3, eNPCSTAND4, eNPCSTAND5,
   eNPCSTAND6, eNPCWALK1, eNPCWALK2, eNPCWALK3, eNPCWALK4, eNPCWALK5,
   eNPCWALK6, eMAXGUYS
};

// enemy families
enum
{
   eeGUY, eeWALK, eeSHOOT, eeTEK, eeLEV, eePEAHAT, eeZORA, eeROCK,
   eeGHINI, eeARMOS, eeKEESE, eeGEL, eeZOL, eeROPE, eeGORIYA, eeTRAP,
   eeWALLM, eeBUBBLE, eeVIRE, eeLIKE, eePOLSV, eeWIZZ, eeAQUA, eeMOLD,
   eeDONGO, eeMANHAN, eeGLEEOK, eeDIG, eeGHOMA, eeLANM, eePATRA, eeGANON,
   eeFBALL, eeGELTRIB, eeZOLTRIB, eeVIRETRIB, eeKEESETRIB, eeNONE
};

// enemy animation styles
enum
{
   aNONE, aFLIP, a2FRM, aOCTO, aTEK, aLEV, aWALK, aZORA, aGHINI, aARMOS,
   aROPE, aWALLM, aDWALK, aVIRE, a3FRM, aWIZZ, aAQUA, aDONGO, aMANHAN,
   aGLEEOK, aDIG, aGHOMA, aLANM, aPHAT, aKEESE, aGANON
};

// enemy patters
enum {pRANDOM, pSIDES};

enum
{
   sBCANDLE, sARROW, sBOMB, sSTAIRS, sSECRET01, sSECRET02, sSECRET03,
   sSECRET04, sSECRET05, sSECRET06, sSECRET07, sSECRET08, sSECRET09,
   sSECRET10, sSECRET11, sSECRET12, sSECRET13, sSECRET14, sSECRET15,
   sSECRET16, sRCANDLE, sWANDFIRE, sDINSFIRE, sSARROW, sGARROW,
   sSBOMB, sBRANG, sMBRANG, sFBRANG, sWANDMAGIC, sREFMAGIC, sREFFIREBALL,
   sSWORD, sWSWORD, sMSWORD, sXSWORD, sSWORDBEAM, sWSWORDBEAM,
   sMSWORDBEAM, sXSWORDBEAM, sHOOKSHOT, sWAND, sHAMMER, sSTRIKE
};

enum
{
   itype_sword, itype_brang, itype_arrow, itype_candle, itype_whistle,
   itype_bait, itype_letter, itype_potion, itype_wand, itype_ring,
   itype_wallet, itype_amulet, itype_shield, itype_bow, itype_raft,
   itype_ladder, itype_book, itype_magickey, itype_bracelet,
   itype_flippers, itype_boots, itype_hookshot, itype_lens, itype_hammer,
   itype_dinsfire, itype_faroreswind, itype_nayruslove, itype_bomb,
   itype_sbomb, itype_clock, itype_key, itype_magiccontainer,
   itype_triforcepiece, itype_map, itype_compass, itype_bosskey,
   itype_max
};

enum {i_sword = 1, i_wsword, i_msword, i_xsword, imax_sword};
enum {i_wbrang = 1, i_mbrang, i_fbrang, imax_brang};
enum {i_warrow = 1, i_sarrow, i_garrow, imax_arrow};
enum {i_bcandle = 1, i_rcandle, imax_candle};
enum {i_recorder = 1, imax_whistle};
enum {i_bait = 1, imax_bait};
enum {i_letter = 1, i_letter_used, imax_letter};
enum {i_bpotion = 1, i_rpotion, imax_potion};
enum {i_wand = 1, imax_wand};
enum {i_bring = 1, i_rring, i_gring, imax_ring};
enum {i_swallet = 1, i_lwallet, imax_wallet};
enum {i_amulet1 = 1, i_amulet2, imax_amulet};
enum {i_smallshield = 1, i_largeshield, i_mirrorshield, imax_shield};
enum {i_shortbow = 1, i_longbow, imax_bow};
enum {i_raft = 1, imax_raft};
enum {i_ladder = 1, imax_ladder};
enum {i_book = 1, imax_book};
enum {i_magickey = 1, imax_magickey};
enum {i_bracelet1 = 1, i_bracelet2, imax_bracelet};
enum {i_flippers = 1, imax_flippers};
enum {i_boots = 1, imax_boots};
enum {i_hookshot = 1, i_longshot, imax_hookshot};
enum {i_lens = 1, imax_lens};
enum {i_hammer = 1, imax_hammer};
enum {i_dinsfire = 1, imax_dinsfire};
enum {i_faroreswind = 1, imax_faroreswind};
enum {i_nayruslove = 1, imax_nayruslove};
// "initialization data" flags (bit numbers in bit string)
enum
{
   idE_RAFT, idE_LADDER, idE_BOOK, idE_KEY,
   idE_FLIPPERS, idE_BOOTS, idE_MAX
};
enum
{
   idI_WAND, idI_LETTER, idI_LENS, idI_HOOKSHOT,
   idI_BAIT, idI_HAMMER, idI_MAX
};
enum { idI_DFIRE, idI_FWIND, idI_NLOVE, idI_MAX2 };
enum { idM_CONTPERCENT, idM_DOUBLEMAGIC, idM_CANSLASH, idM_MAX };
enum
{
   idBP_WOODENPERCENT, idBP_WHITEPERCENT,
   idBP_MAGICPERCENT, idBP_MASTERPERCENT, idBP_MAX
};

/* zelda.h */
#define mSECRET             1      // only overworld and caves use this
#define mVISITED            2      // only overworld uses this

#define mDOOR_UP            1      // only dungeons use this
#define mDOOR_DOWN          2      //        ''
#define mDOOR_LEFT          4      //        ''
#define mDOOR_RIGHT         8      //        ''

#define mITEM               16     // item (main screen)
#define mBELOW              32     // special item (underground)
#define mNEVERRET           64     // enemy never returns
#define mTMPNORET           128    // enemies don't return until you leave the dungeon

#define mLOCKBLOCK          256    // if the lockblock on the screen has been triggered
#define mBOSSLOCKBLOCK      512    // if the bosslockblock on the screen has been triggered

/*********************************/
/******** Enums & Structs ********/
/*********************************/

// magic types
enum  {mgc_none, mgc_dinsfire, mgc_nayruslove, mgc_faroreswind};

// "special" walk flags
enum
{
   spw_none, spw_door, spw_clipright, spw_floater, spw_trap, spw_halfstep,
   spw_water, spw_wizzrobe, spw_clipbottomright
};

// death & fade defs
enum
{
   fade_none, fade_flicker, fade_invisible, fade_flash_die,
   fade_blue_poof
};

/* link.h */
enum {did_fairy = 1, did_candle = 2, did_whistle = 4};

enum
{
   ls_walk, ls_jump, ls_slash, ls_stab, ls_pound, ls_swim, ls_dive,
   ls_hold1, ls_hold2, ls_swimhold1, ls_swimhold2, ls_cast
};

/* zcdata.h: the sounds */
#define SFX_ARROW                        1
#define SFX_BEAM                         2
#define SFX_BOMB                         3
#define SFX_BRANG                        4
#define SFX_CHIME                        5
#define SFX_CHINK                        6
#define SFX_CLEARED                      7
#define SFX_DODONGO                      8
#define SFX_DOOR                         9
#define SFX_EDEAD                        10
#define SFX_EHIT                         11
#define SFX_ER                           12
#define SFX_FIRE                         13
#define SFX_GANON                        14
#define SFX_GASP                         15
#define SFX_HAMMER                       16
#define SFX_HOOKSHOT                     17
#define SFX_MSG                          18
#define SFX_OUCH                         19
#define SFX_PICKUP                       20
#define SFX_PLACE                        21
#define SFX_PLINK                        22
#define SFX_REFILL                       23
#define SFX_ROAR                         24
#define SFX_SCALE                        25
#define SFX_SEA                          26
#define SFX_SECRET                       27
#define SFX_SPIRAL                       28
#define SFX_STAIRS                       29
#define SFX_SWORD                        30
#define SFX_VADER                        31
#define SFX_WAND                         32
#define SFX_WHISTLE                      33
#define SFX_ZELDA                        34
#define SFX_COUNT                        35

/* guydata flags */

#define guy_bhit        0x00000001
#define guy_invisible   0x00000002
#define guy_neverret    0x00000004
#define guy_superman    0x00000008

#define guy_sbombonly   0x00000010
#define inv_brang       0x00000020
#define inv_bomb        0x00000040
#define inv_sbomb       0x00000080

#define inv_arrow       0x00000100
#define inv_L2arrow     0x00000200
#define inv_fire        0x00000400
#define inv_wand        0x00000800

#define inv_magic       0x00001000
#define inv_hookshot    0x00002000
#define inv_hammer      0x00004000
#define inv_L3brang     0x00008000

#define inv_L1sword     0x00010000
#define inv_L3sword     0x00020000
#define inv_L1beam      0x00040000
#define inv_L3beam      0x00080000

#define inv_refbeam     0x00100000
#define inv_refmagic    0x00200000
#define inv_refball     0x00400000
#define inv_extra       0x00800000

#define inv_front       0x01000000
#define inv_left        0x02000000
#define inv_right       0x04000000
#define inv_back        0x08000000

#define weak_whistle    0x10000000
#define weak_arrow      0x20000000
#define weak_L3brang    0x40000000
#define lens_only       0x80000000

/* guydata: an enemy's numbers */
typedef struct {
    uint32_t flags;
    uint16_t tile;
    int16_t  hp;
    int16_t  family, cset, anim, frate;
    int16_t  dp, wdp, weapon;
    int16_t  rate, hrate, step, homing, grumble;
    int16_t  item_set, misc1, misc2, bosspal;
    int16_t  startx, starty;
    int16_t  foo1, foo2, foo3, foo4, foo5, foo6;
} guydata;

#define MAXGUYS 256
extern const guydata default_guys[eMAXGUYS];
