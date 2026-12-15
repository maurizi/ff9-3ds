/* Declarative test launch through normal loaders. No CPU state, stack,
 * executable bytes or runtime pointers are imported. */
#include "psyq_port.h"
#define printf port_psx_printf_declaration
#include "ff9.h"
#undef printf
#include "port_settings.h"
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
void psx_cd_select_disc(unsigned);
void o14_opening_initNewGame(void);
void o14_opening_findSceneSectors(void);
void port_scenario_set_enemy_hp(const int *values);
s32 chr_resetToLevel(s32,s32,u8);
int port_scenario_running(void); /* (below: a scenario is what runs) */
int port_scenario_cast_on; /* (btl_setCmd's patch reads the command only with a cast= key) */
int port_scenario_enemy_cast_on; /* (btl_setEnemyCmd's patch: only with an enemy_cast= key) */
static int scenario_enemy_cast=-1;
static unsigned scenario_blendtest_at=420; /* blendtest_at=N: at VBlank N */
static int scenario_se=-1; static unsigned scenario_se_at=600; /* se=ID[,VBLANK]: at that VBlank the music and every sound effect stopped and that sound effect played alone through the mode's sound hook (its data must be loaded there: a recording for tools/banner3d.py's renderer to be checked against) */
static int scenario_blendtest; /* blendtest=C: port_scenario_vblank's tables, the polygon's colour C (+ 256: the PS1's dithering on; + 512: its mask bit set by the polygon, GP0 E6) */
static struct {
    int blackjack; /* blackjack=1 with field_exit=4: the ending's movie skipped and The End's code taken (blackjack_ui.c) */
    int wm_set,wm_x,wm_y,wm_z,wm_rot,wm_yaw; /* wmpos=X,Y,Z,ROT,YAW: the world map's player there and its camera turned so (a 3DS capture's log line) */
    int talk_uid,talk_after,talk_auction; /* talk=UID[,FRAMES]: talk to that object once the player has control (decomp R40) */
    int talk_tag; /* talk=UID,FRAMES,TAG: its function TAG instead of its talk (3), e.g. a menu the talk reaches only on foot */
    int fvar_n,fvar[8][2]; /* fieldvar.N=V: field variable byte N set to V just before the talk (a scene's step, e.g. the one a line is in) */
    int place_uid,place_x,place_z,place_dir,place_set; /* place=UID,X,Z,DIR8: the object put there first (as op 1D) */
    int drive_n,drive_field[8]; unsigned drive_pad[8]; /* drive=F:BTN+BTN,...: in field F with control, those held */
    int drive_wait_lo,drive_wait_hi; /* drive_wait=A-B: frames of control first, a different count each field (A..B) */
    int atb; /* atb=active|wait: the battle setting (GameState.config bit 3); -1 as it is */
    int quina; /* quina=1: character record 5 joins as Quina (the game's PARTY_JOIN 05 01 05 05 05, decomp R40) */
    int cast_cmd,cast_abil,cast_actor,cast_targets; /* cast=CMD,ABIL[,ACTOR[,TARGETS]]: a party member's Attack queued as that command (port_scenario_cast) */
    int chocograph; /* GameData.chocograph (1-24, 0 none): the one the chocobo digs for (not an event byte, decomp R37) */
    int enabled,consumed,kind,disc,field,battle,world,world_explicit,level,story,field_explicit,return_field_ready,enemy_hp_applied,summons_seen,gil,tetra;
    int menu,menu_arg; /* kind=field: menu=TYPE[,ARG] opens that menu once the field is ready (4,2: the save menu) */
    unsigned seed;
    int party[4],hp[4],enemy_hp[4],trance[4],preset[4],equip[4][5];
    u8 events[0x800],events_set[0x800/8]; /* (bytes and a bit each: the heap is tight) */
    s8 items[256]; /* -1: unset (counts 0-99) */
    u8 cards[100]; /* card.ID=N: N copies of card ID added (the game's card_add, its stats rolled) */
    u8 keyitems[0x100/8]; /* keyitem.ID=1: key item ID held (keyItem_add) */
    char characters[256],event_blob[256];
} scenario;
static int number(const char *s,int low,int high) {
    char *end;errno=0;long n=strtol(s,&end,0);
    if(errno==ERANGE || end==s || *end || n<low || n>high) port_fatal("scenario: invalid value %s",s);
    return (int)n;
}
void port_scenario_load(const char *path) {
    FILE *f=fopen(path,"r");
    if(!f) port_fatal("scenario: cannot open %s",path);
    __builtin_memset(&scenario,0,sizeof scenario);
    scenario.disc=1;scenario.field=70;scenario.battle=-1;scenario.world=0x2331;
    scenario.level=-1;scenario.story=-1;scenario.gil=-1;scenario.seed=1;scenario.atb=-1;
    for(int i=0;i<4;++i) {scenario.party[i]=i;scenario.hp[i]=scenario.enemy_hp[i]=scenario.trance[i]=scenario.preset[i]=-1;for(int j=0;j<5;++j) scenario.equip[i][j]=-1;}
    for(int i=0;i<256;++i) scenario.items[i]=-1;
    char line[512];
    while(fgets(line,sizeof line,f)) {
        if(!__builtin_strchr(line,'\n') && !feof(f)) port_fatal("scenario: line too long");
        char *s=line;while(*s==' ' || *s=='\t') ++s;
        if(!*s || *s=='#' || *s=='\n') continue;
        char *eq=__builtin_strchr(s,'=');if(!eq) port_fatal("scenario: expected key=value");*eq++=0;
        char *key_end=eq-1;while(key_end>s && (key_end[-1]==' ' || key_end[-1]=='\t')) *--key_end=0;
        while(*eq==' ' || *eq=='\t') ++eq;
        char *end=eq+__builtin_strlen(eq);while(end>eq && (end[-1]=='\n' || end[-1]=='\r' || end[-1]==' ' || end[-1]=='\t')) *--end=0;
        if(!__builtin_strcmp(s,"kind")) {
            if(!__builtin_strcmp(eq,"field")) scenario.kind=1;
            else if(!__builtin_strcmp(eq,"battle")) scenario.kind=2;
            else if(!__builtin_strcmp(eq,"world")) scenario.kind=3;
            else port_fatal("scenario: kind must be field, battle or world");
        } else if(!__builtin_strcmp(s,"disc")) scenario.disc=number(eq,1,4);
        else if(!__builtin_strcmp(s,"field")) {scenario.field=number(eq,0,32767);scenario.field_explicit=1;}
        else if(!__builtin_strcmp(s,"battle")) scenario.battle=number(eq,0,65535);
        else if(!__builtin_strcmp(s,"world")) {scenario.world=number(eq,0,65535);scenario.world_explicit=1;}
        else if(!__builtin_strcmp(s,"chocograph")) scenario.chocograph=number(eq,0,24);
        else if(!__builtin_strcmp(s,"blackjack")) scenario.blackjack=number(eq,0,1);
        else if(!__builtin_strcmp(s,"talk")) { char *c=__builtin_strchr(eq,','); if(c) { char *t=__builtin_strchr(c+1,','); if(t) *t=0,scenario.talk_tag=number(t+1,0,255); *c=0,scenario.talk_after=number(c+1,0,100000); } scenario.talk_uid=number(eq,1,255); }
        else if(!__builtin_strcmp(s,"wmpos")) { if(sscanf(eq,"%d,%d,%d,%d,%d",&scenario.wm_x,&scenario.wm_y,&scenario.wm_z,&scenario.wm_rot,&scenario.wm_yaw)!=5) port_fatal("scenario: wmpos needs five numbers"); scenario.wm_set=1; }
        else if(!__builtin_strncmp(s,"fieldvar.",9) && scenario.fvar_n<8) {scenario.fvar[scenario.fvar_n][0]=number(s+9,0,0x4F);scenario.fvar[scenario.fvar_n++][1]=number(eq,0,255);}
        else if(!__builtin_strncmp(s,"setting.",8)) { int k=port_setting_index(s+8); if(k<0) port_fatal("scenario: no setting %s",s+8); port_setting_put(k,number(eq,-1000,1000)); } /* (this run's, not written to settings.cfg) */
        else if(!__builtin_strncmp(s,"env.",4)) setenv(s+4,eq,1); /* (a test knob the port reads with getenv) */
        else if(!__builtin_strncmp(s,"setting_at.",11)) { char *at=__builtin_strchr(eq,'@'); int k=port_setting_index(s+11); if(k<0 || !at) port_fatal("scenario: setting_at.NAME=V@FRAME"); *at=0; port_setting_at(k,number(eq,-1000,1000),number(at+1,0,10000000)); }
        else if(!__builtin_strcmp(s,"talk_auction")) scenario.talk_auction=number(eq,0,1);
        else if(!__builtin_strcmp(s,"quina")) scenario.quina=number(eq,0,1);
        else if(!__builtin_strcmp(s,"place")) {
            char *c1=__builtin_strchr(eq,','),*c2=c1?__builtin_strchr(c1+1,','):0,*c3=c2?__builtin_strchr(c2+1,','):0;
            if(!c3) port_fatal("scenario: place=UID,X,Z,DIR");
            *c1=*c2=*c3=0;
            scenario.place_uid=number(eq,1,255);scenario.place_x=number(c1+1,-32768,32767);
            scenario.place_z=number(c2+1,-32768,32767);scenario.place_dir=number(c3+1,0,255);scenario.place_set=1;
        }
        else if(!__builtin_strcmp(s,"drive")) { /* drive=153:UP+CROSS,154:DOWN+CROSS (port_scenario_pad) */
            static const struct { const char *n; unsigned b; } names[] = {{"UP",0x10},{"RIGHT",0x20},{"DOWN",0x40},{"LEFT",0x80},
                {"TRIANGLE",0x1000},{"CIRCLE",0x2000},{"CROSS",0x4000},{"SQUARE",0x8000},{"L1",0x400},{"R1",0x800},{"START",0x8},{"SELECT",0x1}};
            for(char *e=eq; e && *e && scenario.drive_n<8;) {
                char *next=__builtin_strchr(e,','); if(next) *next=0;
                char *colon=__builtin_strchr(e,':'); if(!colon) port_fatal("scenario: drive=FIELD:BUTTON+BUTTON,...");
                *colon=0; scenario.drive_field[scenario.drive_n]=number(e,0,4095);
                unsigned pad=0;
                for(char *b=colon+1; b && *b;) {
                    char *plus=__builtin_strchr(b,'+'); if(plus) *plus=0;
                    unsigned k=0; for(; k<sizeof names/sizeof names[0] && __builtin_strcmp(names[k].n,b); k++) ;
                    if(k==sizeof names/sizeof names[0]) port_fatal("scenario: drive: no button %s",b);
                    pad|=names[k].b; b=plus?plus+1:0;
                }
                scenario.drive_pad[scenario.drive_n++]=pad; e=next?next+1:0;
            }
        }
        else if(!__builtin_strcmp(s,"drive_wait")) {
            char *dash=__builtin_strchr(eq,'-');
            if(dash) *dash=0;
            scenario.drive_wait_lo=number(eq,0,100000); scenario.drive_wait_hi=dash?number(dash+1,scenario.drive_wait_lo,100000):scenario.drive_wait_lo;
        }
        else if(!__builtin_strcmp(s,"level")) scenario.level=number(eq,1,99);
        else if(!__builtin_strcmp(s,"story")) scenario.story=number(eq,0,65535);
        else if(!__builtin_strcmp(s,"gil")) scenario.gil=number(eq,0,9999999);
        else if(!__builtin_strcmp(s,"atb")) {
            if(!__builtin_strcmp(eq,"active")) scenario.atb=0;
            else if(!__builtin_strcmp(eq,"wait")) scenario.atb=1;
            else port_fatal("scenario: atb is active or wait, not %s",eq);
        }
        else if(!__builtin_strcmp(s,"menu")) {
            char *comma=__builtin_strchr(eq,',');
            if(comma) *comma=0,scenario.menu_arg=number(comma+1,0,0xFFFF);
            scenario.menu=1+number(eq,0,8);
        }
        else if(!__builtin_strcmp(s,"tetra")) scenario.tetra=number(eq,0,1)?9:0; /* kind=field: then a card game */
        else if(!__builtin_strcmp(s,"field_exit")) { /* kind=field: then this exit: 4 the ending, 7 game over, 9 cards */
            scenario.tetra=number(eq,4,9);
            if(scenario.tetra!=4 && scenario.tetra!=7 && scenario.tetra!=9) port_fatal("scenario: field_exit must be 4, 7 or 9");
        }
        else if(!__builtin_strcmp(s,"summons_seen")) scenario.summons_seen=number(eq,0,65535);
        else if(!__builtin_strcmp(s,"seed")) scenario.seed=(unsigned)number(eq,0,0x7fffffff);
        else if(!__builtin_strcmp(s,"party")) {
            int used=0;
            if(sscanf(eq,"%d,%d,%d,%d%n",scenario.party,scenario.party+1,scenario.party+2,scenario.party+3,&used)!=4 || eq[used]) port_fatal("scenario: party needs four indices");
            for(int i=0;i<4;++i) {
                if(scenario.party[i]<-1 || scenario.party[i]>8) port_fatal("scenario: party outside -1..8");
                for(int j=0;j<i;++j) if(scenario.party[i]>=0 && scenario.party[i]==scenario.party[j]) port_fatal("scenario: duplicate party member");
            }
            if(scenario.party[0]<0) port_fatal("scenario: first party slot must be occupied");
        } else if(!__builtin_strcmp(s,"characters") || !__builtin_strcmp(s,"events")) {
            char *dst=!__builtin_strcmp(s,"characters")?scenario.characters:scenario.event_blob;
            if(__builtin_strlen(eq)>=256) port_fatal("scenario: blob path too long");
            __builtin_strcpy(dst,eq);
        } else if(!__builtin_strncmp(s,"enemy_hp.",9)) scenario.enemy_hp[number(s+9,0,3)]=number(eq,1,65535);
        else if(!__builtin_strcmp(s,"cast")) {
            int v[4]={0,0,-1,0},n=0; char *q=eq;
            while(n<4) { char *e; long x=strtol(q,&e,0); if(e==q) port_fatal("scenario: invalid cast %s",eq); v[n++]=(int)x; if(*e!=',') break; q=e+1; }
            if(n<2 || v[0]<1 || v[0]>0x30 || v[1]<0 || v[1]>(v[0]==0x0E?0xFF:0xBF) || v[2]>8 || v[3]<0 || v[3]>255) port_fatal("scenario: invalid cast %s",eq);
            scenario.cast_cmd=v[0]; scenario.cast_abil=v[1]; scenario.cast_actor=v[2]; scenario.cast_targets=v[3];
            port_scenario_cast_on=1;
        }
        else if(!__builtin_strcmp(s,"enemy_cast")) {scenario_enemy_cast=number(eq,0,17);port_scenario_enemy_cast_on=1;}
        else if(!__builtin_strcmp(s,"blendtest")) scenario_blendtest=number(eq,1,65535);
        else if(!__builtin_strcmp(s,"blendtest_at")) scenario_blendtest_at=(unsigned)number(eq,1,100000);
        else if(!__builtin_strcmp(s,"se")) { char *c=__builtin_strchr(eq,','); if(c) { *c=0; scenario_se_at=(unsigned)strtoul(c+1,0,0); } scenario_se=(int)strtoul(eq,0,0); }
        else if(!__builtin_strncmp(s,"trance.",7)) scenario.trance[number(s+7,0,3)]=number(eq,0,255);
        else if(!__builtin_strncmp(s,"preset.",7)) scenario.preset[number(s+7,0,3)]=number(eq,0,19);
        else if(!__builtin_strncmp(s,"hp.",3)) scenario.hp[number(s+3,0,3)]=number(eq,0,9999);
        else if(!__builtin_strncmp(s,"event.",6)) {int e=number(s+6,0,0x7ff);scenario.events[e]=(u8)number(eq,0,255);scenario.events_set[e>>3]|=(u8)(1u<<(e&7));}
        else if(!__builtin_strncmp(s,"item.",5)) scenario.items[number(s+5,0,255)]=(s8)number(eq,0,99);
        else if(!__builtin_strncmp(s,"card.",5)) scenario.cards[number(s+5,0,99)]=(u8)number(eq,0,99);
        else if(!__builtin_strncmp(s,"keyitem.",8)) {int k=number(s+8,0,255);if(number(eq,0,1)) scenario.keyitems[k>>3]|=(u8)(1u<<(k&7));}
        else if(!__builtin_strncmp(s,"equip.",6)) {
            int slot=number(s+6,0,3),used=0,*v=scenario.equip[slot];
            if(sscanf(eq,"%d,%d,%d,%d,%d%n",v,v+1,v+2,v+3,v+4,&used)!=5 || eq[used]) port_fatal("scenario: equipment needs five IDs");
            for(int i=0;i<5;++i) if(v[i]<0 || v[i]>255) port_fatal("scenario: equipment outside 0..255");
        } else port_fatal("scenario: unknown key %s",s);
    }
    if(ferror(f)) port_fatal("scenario: error reading %s",path);
    fclose(f);
    if(!scenario.kind || (scenario.kind==2 && scenario.battle<0)) port_fatal("scenario: kind and battle ID required");
    /* (kind=field: the field's first battle, which its own story starts (Necron's, from field 2928: the ending after it)) */
    if(scenario.kind!=1 && scenario.kind!=2) for(int i=0;i<4;i++) if(scenario.enemy_hp[i]>=0)
        port_fatal("scenario: enemy_hp requires kind=battle or kind=field");
    scenario.enabled=1;psx_cd_select_disc((unsigned)scenario.disc);
    port_log("scenario configured: disc %d, %s %d\n",scenario.disc,scenario.kind==1?"field":scenario.kind==2?"battle":"world",
             scenario.kind==1?scenario.field:scenario.kind==2?scenario.battle:scenario.world);
}
static void load_blob(const char *path,void *data,size_t size) {
    if(!*path) return;
    FILE *f=fopen(path,"rb");
    if(!f || fread(data,1,size,f)!=size || fgetc(f)!=EOF) port_fatal("scenario: blob %s must be %u bytes",path,(unsigned)size);
    fclose(f);
}
/* Field/battle initialization normally reseeds from a hardware counter. */
s32 port_scenario_seed(s32 ordinary_seed) {
    return scenario.enabled ? (s32)scenario.seed : ordinary_seed;
}
void port_scenario_battle_ready(void) {
    if(!scenario.enabled || !scenario.consumed || (scenario.kind!=1 && scenario.kind!=2) || scenario.enemy_hp_applied) return;
    scenario.enemy_hp_applied=1;
    for(int i=0;i<4;i++) if(scenario.enemy_hp[i]>=0) {
        port_scenario_set_enemy_hp(scenario.enemy_hp);
        return;
    }
}
/* A battle the world map starts (kind=battle with world=): it returns there, as the world map's own exit sets up
 * (ovl_0c: its file's sectors as the return sectors, unkA 3; ovl_0b btl_initReturnInfo keeps the world id). */
static void prepare_return_world(GameData *d) {
    u8 mode=g_gameState->mode;
    d->worldId=(u16)scenario.world;
    g_gameState->mode=3;o14_opening_findSceneSectors();g_gameState->mode=mode;
    if(d->sceneSectors[1]<=0) port_fatal("scenario: world map %d absent on disc %d",scenario.world,scenario.disc);
    for(int i=0;i<2;i++) {
        d->returnSector[i]=d->sceneSector[i];d->returnSectors[i]=d->sceneSectors[i];
    }
    g_gameState->prevMode=3;
    scenario.return_field_ready=1;
}
static void prepare_return_field(GameData *d) {
    typedef struct {u16 field,area;u32 sector;} FieldEntry;
    _Static_assert(sizeof(FieldEntry)==8,"field directory entry layout");
    DirInfo *dirs=g_gameState->dirs;
    const FieldEntry *entries=(const FieldEntry *)(g_loadAreaEnd+(0x14c700-LOAD_AREA_JP_DELTA)+(dirs[4].tableSector<<11));
    int found=0;
    for(int i=0;i<dirs[4].count;i++) if(entries[i].field==scenario.field) {found=1;break;}
    if(!found) {
        if(scenario.field_explicit) port_fatal("scenario: return field %d absent on disc %d",scenario.field,scenario.disc);
        /* A battle-only fixture still needs a field to return to: without one the game preloads stale sectors as the
         * return field while the rewards run, over ovl_65's own data. The disc's first field stands in. */
        if(dirs[4].count<=0) port_fatal("scenario: no field on disc %d to return to",scenario.disc);
        scenario.field=entries[0].field;d->fieldId=(u16)scenario.field;
        port_log("scenario: battle returns to field %d (the disc's first)\n",scenario.field);
    }
    u8 mode=g_gameState->mode;
    g_gameState->mode=1;o14_opening_findSceneSectors();g_gameState->mode=mode;
    for(int i=0;i<2;i++) {
        d->returnSector[i]=d->sceneSector[i];d->returnSectors[i]=d->sceneSectors[i];
    }
    scenario.return_field_ready=1;
}
/* Scenario diagnostics only. Validate the current archive's directory before
 * a synthetic story state can send the loader to an absent resource. The IDs are
 * copied at bootstrap, while the in-RAM directory is intact: its area is later
 * shared with movie buffers (MBG_init) and battle data, and the game reloads it
 * before its own lookups. */
static u32 field_ids[4096/32]; /* (a bit per field ID: the heap is short) */
static int n_field_ids=-1;
static void cache_field_ids(void) {
    typedef struct {u16 field,area;u32 sector;} FieldEntry;
    _Static_assert(sizeof(FieldEntry)==8,"field directory entry layout");
    DirInfo *dirs=g_gameState->dirs;
    const FieldEntry *entries=(const FieldEntry *)(g_loadAreaEnd+(0x14c700-LOAD_AREA_JP_DELTA)+(dirs[4].tableSector<<11));
    __builtin_memset(field_ids,0,sizeof field_ids);
    for(n_field_ids=0;n_field_ids<dirs[4].count;n_field_ids++) {
        if(entries[n_field_ids].field>=4096) port_fatal("scenario: field %d past the bitmap",(int)entries[n_field_ids].field);
        field_ids[entries[n_field_ids].field>>5]|=1u<<(entries[n_field_ids].field&31);
    }
}
static int disc_changed;
void port_scenario_disc_changed(void) { disc_changed=1; } /* (port/game/disc_change.c) */
void port_scenario_field_entering(int field) {
    if(!scenario.enabled || !scenario.consumed) return;
    if(disc_changed) return; /* (a disc changed during the run: its fields aren't checked against the fixture's disc) */
    if(n_field_ids<0) cache_field_ids();
    port_log("scenario field entering: %d\n",field);
    if(field>=0 && field<4096 && (field_ids[field>>5]>>(field&31)&1)) return;
    port_fatal("scenario: unavailable field %d in current archive (initial fixture disc %d, field %d); supply appropriate story/event state",
               field,scenario.disc,scenario.field);
}
void port_scenario_field_exit(int reason); /* (scenario_field.c, ovl_0a's) */
void port_scenario_field_ready(int field) {
    if(scenario.enabled && scenario.consumed) {
        port_log("scenario field ready: %d\n",field);
        if(scenario.tetra>0 && scenario.kind==1) { /* (once: the card game returns to the field) */
            port_scenario_field_exit(scenario.tetra);
            port_log("scenario: field exit %d\n",scenario.tetra);
            scenario.tetra=-1;
        }
        if(scenario.menu>0 && scenario.kind==1) {
            if(scenario.menu-1==3) { /* (party select: its request, as event op B2 builds it: the party, the rest in reserve) */
                static u8 req[24] __attribute__((aligned(4)));
                __builtin_memset(req,0xFF,sizeof req);
                req[0]=(u8)(scenario.menu_arg ? scenario.menu_arg : 4);
                req[1]=req[2]=req[3]=0;
                int n=0,r=0;
                for(int i=0;i<4;i++) {
                    Character *c=g_gameState->gameData->party[i];
                    if(c) req[4+n++]=(u8)(c-g_gameState->gameData->characters);
                }
                for(int id=0;id<9 && r<8;id++) {
                    int inp=0;
                    for(int k=0;k<n;k++) inp|=req[4+k]==id;
                    if(!inp) req[8+r++]=(u8)id;
                }
                __builtin_memset(req+16,0,8);
                menu_open(3,(s32)req);
            } else
            menu_open(scenario.menu-1,scenario.menu_arg);
            port_log("scenario: menu %d,%d\n",scenario.menu-1,scenario.menu_arg);
            scenario.menu=-1;
        }
    }
}
/* Battle-only fixtures may omit a field unavailable on their disc, but an
 * actual return requires valid saved ranges instead of an unbounded CD read. */
void port_scenario_validate_return(void) {
    if(scenario.enabled && scenario.consumed && scenario.kind==2 && !scenario.return_field_ready)
        port_fatal("scenario: battle returned to field %d without valid return-field context; set field= to an on-disc field",scenario.field);
}
/* Bytes of a CD extent read a sector at a time into one sector of stack (port_scenario's bundle lookups) */
typedef struct { int sector,size,cached; u8 buf[2048]; } SectorCursor;
static u8 cur_u8(SectorCursor *c,int off) {
    if(off<0 || off>=c->size) port_fatal("scenario: encounter bundle read past its extent (%d)",off);
    int s=off>>11;
    if(s!=c->cached) {cd_readAsync(c->sector+s,2048,c->buf,NULL);while(cd_getState()) {}c->cached=s;}
    return c->buf[off&2047];
}
static u32 cur_u16(SectorCursor *c,int off) {return cur_u8(c,off)|(u32)cur_u8(c,off+1)<<8;}
static u32 cur_u32(SectorCursor *c,int off) {return cur_u16(c,off)|cur_u16(c,off+2)<<16;}
static void prepare_battle_resources(GameData *d) {
    /* The ordinary field/world transition supplies these two CD ranges.
     * Resolve the encounter's bundle and its background dependency directly
     * from the selected disc's own directories instead of fabricating them. */
    DirInfo *dirs=g_gameState->dirs;
    FileIdEntry *entries=(FileIdEntry *)(g_loadAreaEnd+(0x14c700-LOAD_AREA_JP_DELTA)+(dirs[5].tableSector<<11));
    int found=-1;
    for(int i=0;i<dirs[5].count;++i) if(entries[i].id==scenario.battle) {found=i;break;}
    if(found<0) port_fatal("scenario: battle %d is absent on disc %d",scenario.battle,scenario.disc);
    d->sceneSector[0]=entries[found].sector;
    d->sceneSectors[0]=entries[found+1].sector-entries[found].sector;
    int size=d->sceneSectors[0]<<11;if(size>0x2800) size=0x2800;
    if(size<=0) port_fatal("scenario: invalid encounter bundle extent");
    /* the bundle's DB container read a sector at a time (the heap has no room for its 10 KB head at bootstrap):
     * block 0x14's item 0, the dependency table {u16 ?, u16 n, n x {key, sector, sectors, split}} */
    SectorCursor c={.sector=g_gameState->imgSector+d->sceneSector[0],.size=size,.cached=-1};
    if(cur_u8(&c,0)!=0xdb) port_fatal("scenario: encounter bundle is not a DB container");
    int table=-1;
    for(int i=0,n=cur_u8(&c,1);i<n && table<0;++i) {
        int ent=4+i*4;u32 v=cur_u32(&c,ent);
        if(((v>>24)&0x7f)!=0x14) continue;
        int blk=ent+(int)(v&0xffffff),cnt=cur_u8(&c,blk+1),ofs=(blk+4+cnt*2+3)&~3;
        for(int j=0;j<cnt;++j) if(cur_u16(&c,blk+4+2*j)==0) {int o=ofs+4*j;table=o+(int)(cur_u32(&c,o)&0xffffff);break;}
    }
    if(table<0) port_fatal("scenario: encounter dependency table missing");
    found=0;
    for(int i=0,n=cur_u16(&c,table+2);i<n;++i) {
        int e=table+4+16*i;
        if((cur_u32(&c,e)&0xff0000)!=0xc0000) continue;
        if(found++) port_fatal("scenario: multiple backgrounds require explicit selection");
        d->sceneSector[1]=cur_u32(&c,e+4);
        d->sceneSectors[1]=cur_u32(&c,e+8);
    }
    if(!found || d->sceneSectors[1]<=0) port_fatal("scenario: encounter background dependency missing");
}
void port_scenario_bootstrap(void) {
    if(!scenario.enabled || scenario.consumed) return;
    scenario.consumed=1;
    /* Main has initialized allocator/file tables/GPU/GameData. Use the
     * title overlay's New Game initializer without entering its loop. */
    game_loadModeOverlay(0);o14_opening_initNewGame();
    cache_field_ids();
    GameData *d=g_gameState->gameData;
    d->firstUseFxSeen=(u16)scenario.summons_seen;
    if(scenario.gil>=0) d->gil=(u32)scenario.gil;
    if(scenario.atb>=0) g_gameState->config=(g_gameState->config&~(1u<<CFG_BIT_ATB))|((unsigned)scenario.atb<<CFG_BIT_ATB);
    _Static_assert(sizeof(Character)==0x90,"scenario character layout");
    load_blob(scenario.characters,d->characters,sizeof d->characters);
    load_blob(scenario.event_blob,&g_evtGlobalVars,sizeof g_evtGlobalVars);
    if(scenario.story>=0) g_evtGlobalVars.h[0]=(s16)scenario.story;
    for(int i=0;i<0x800;++i) if(scenario.events_set[i>>3]&(1u<<(i&7))) g_evtGlobalVars.b[i]=scenario.events[i];
    for(int id=0;id<100;++id) for(int k=0;k<scenario.cards[id];++k) card_add(id);
    for(int id=0;id<256;++id) if(scenario.keyitems[id>>3]>>(id&7)&1) keyItem_add(id);
    for(int id=0;id<256;++id) if(scenario.items[id]>=0) {
        ItemSlot *slot=item_findSlot_inline(id);
        if(!slot && scenario.items[id]) {
            for(int i=0;i<256;++i) if(!d->items.slots[i].count) {slot=&d->items.slots[i];break;}
            if(!slot) port_fatal("scenario: item inventory full");
            slot->id=(u8)id;
        }
        if(slot) slot->count=(u8)scenario.items[id];
    }
    for(int i=0;i<4;++i) {
        int ch=scenario.party[i];party_setMember(i,ch);if(ch<0) continue;
        Character *c=&d->characters[ch];
        if(scenario.preset[i]>=0) {
            int preset=scenario.preset[i];
            u8 flags=chr_getClassFlags(preset);
            if(chr_getClass(preset)!=g_chrAppearanceTypes[ch][(flags>>4)&1])
                port_fatal("scenario: preset %d incompatible with character %d",preset,ch);
            c->info.b.row=preset;
            c->classFlags=flags;
            int defaults=chr_getDefaultSet(c);
            chr_setDefaultName(c->name,defaults);
            chr_setDefaultEquip(c->equip,defaults);
        }
        for(int j=0;j<5;++j) if(scenario.equip[i][j]>=0) c->equip[j]=(u8)scenario.equip[i][j];
        c->info.b.kind=chr_calcAppearance(c->info.b.id,(c->classFlags>>4)&1,c->equip);
        if(scenario.level>0 || scenario.preset[i]>=0) chr_resetToLevel(ch,scenario.level>0?scenario.level:c->level,1);
        if(scenario.trance[i]>=0) c->trance=(u8)scenario.trance[i];
        if(scenario.hp[i]>=0) {if(scenario.hp[i]>c->maxHp) port_fatal("scenario: HP exceeds maximum");c->hp=(u16)scenario.hp[i];}
    }
    if(scenario.chocograph) d->chocograph=scenario.chocograph;
    if(scenario.quina) { void chr_join(s32, u8, s32); /* (the game's PARTY_JOIN 05 01 05 05 05 on record 5: Quina, not Cinna) */
        static const u8 name[10]={0x20,0x44,0x38,0x3D,0x30,0xFF,0xFF,0xFF,0xFF,0xFF};
        Character *c=&d->characters[5];
        c->classFlags=0x05;
        c->info.b.row=5;
        chr_join(5,1,5);
        __builtin_memcpy(c->name,name,10);
        *(u32 *)&c->info=0x00005EE5u;
        g_evtGlobalVars.b[0x13]|=0x20;
    }
    rand_init((s32)scenario.seed);g_gameState->mode=(u8)scenario.kind;
    g_gameState->prevMode=1; /* ordinary battle entry from a field */
    d->fieldId=(u16)scenario.field;
    if(scenario.kind==1) o14_opening_findSceneSectors();
    else if(scenario.kind==3) { /* as a save made on the world map: wm_load picks the world script by worldId and area (68 for
                                  * every world file: decomp R37) */
        d->worldId=(u16)scenario.world;d->worldAreaId=68;o14_opening_findSceneSectors();
    }
    else {
        if(scenario.world_explicit) prepare_return_world(d); else prepare_return_field(d);
        prepare_battle_resources(d);d->battleId=(u16)scenario.battle;
    }
#ifndef PORT_NDS
    { /* FF9_SCENARIO_EXPORT=DIR (host): the party and story as bootstrapped, for the original PS1 to take the same
       * state (tools/psx_field_fixture.py, tools/psx_battle_fixture.py) */
        const char *dir=getenv("FF9_SCENARIO_EXPORT");
        if(dir&&*dir) {
            char path[512];FILE *f;
            snprintf(path,sizeof path,"%s/characters.bin",dir);
            if((f=fopen(path,"wb"))) {fwrite(d->characters,1,sizeof d->characters,f);fclose(f);}
            snprintf(path,sizeof path,"%s/events.bin",dir);
            if((f=fopen(path,"wb"))) {fwrite(&g_evtGlobalVars,1,sizeof g_evtGlobalVars,f);fclose(f);}
        }
    }
#endif
    port_log("scenario entered without title/intro: mode %d, disc %d, id %d\n",scenario.kind,scenario.disc,
             scenario.kind==1?scenario.field:scenario.kind==2?scenario.battle:scenario.world);
}

int port_scenario_blackjack(void) { return scenario.enabled && scenario.blackjack; }

/* once a frame between the message update and the object update (field_hud.c's evt_updateObjects): the placing and
 * the talking a fixture asks for, once the player has control (decomp R40) */
void o0a_bgi_setActorActive(s32, s32);
void chr_join(s32, u8, s32);
void port_scenario_object_step(void) {
    static int frames, done_place, done_talk;
    if(!scenario.enabled || (!scenario.talk_uid && !scenario.place_set) || g_gameState->mode!=1) return;
    if(!g_evtState || !g_evtState->controlEnabled) return;
    if(scenario.place_set && !done_place) {
        EvtObject *o=evt_getObject(scenario.place_uid);
        if(!o) return;
        int model=o->modelId!=EVT_MODEL_NONE;
        if(model) o0a_bgi_setActorActive(o->modelSlot,0);
        o->pos.vx=o->prevPos.vx=(s16)scenario.place_x;
        o->pos.vy=o->prevPos.vy=-0x8000;
        o->pos.vz=o->prevPos.vz=(s16)scenario.place_z;
        if(model) o0a_bgi_setActorActive(o->modelSlot,1);
        if(o->kind==EVT_KIND_ACTOR) { o->moveDistSq=EVT_MOVE_DIST_NONE; o->pitch=0; o->moveFlags&=~(EVT_MOVE_FACING_SET|EVT_MOVE_APPROACHING); }
        o->pos.rotY=(s16)(scenario.place_dir<<4);
        g_evtPosSetThisFrame=1;
        done_place=1;
        port_log("scenario: placed uid %d at %d,%d\n",scenario.place_uid,scenario.place_x,scenario.place_z);
        return;
    }
    if(!scenario.talk_uid || done_talk || ++frames<scenario.talk_after) return;
    if(scenario.talk_auction) { /* (an NPC bid up, the auctioneer free: Fu8[0x39] 1..5, Fu8[0x3C] 0) */
        u8 top=g_evtState->fieldVars[0x39];
        if(top<1 || top>5 || g_evtState->fieldVars[0x3C]) return;
    }
    EvtObject *o=evt_getObject(scenario.talk_uid);
    if(!o) return;
    for(int i=0;i<scenario.fvar_n;++i) g_evtState->fieldVars[scenario.fvar[i][0]]=(u8)scenario.fvar[i][1];
    evt_callObjectFunc(o,1,scenario.talk_tag?scenario.talk_tag:3,0);
    done_talk=1;
    port_log("scenario: talked to uid %d\n",scenario.talk_uid);
}

/* wmpos=: (world_navi.c, each world frame) 1 with the place once, the world running */
int port_scenario_wmpos(int *x, int *y, int *z, int *rot, int *yaw) {
    if(!scenario.enabled || !scenario.wm_set) return 0;
    *x=scenario.wm_x; *y=scenario.wm_y; *z=scenario.wm_z; *rot=scenario.wm_rot; *yaw=scenario.wm_yaw;
    return 1;
}

/* enemy_cast=K: (btl_setEnemyCmd's counted patch) an enemy's turn plays attack K of the encounter's table instead of the
 * one its script chose, when K is one of that enemy's own: a sequence's animations are counted from its base in the
 * encounter's list (Battle.seq.seqFlags, a byte a sequence), which an enemy type's sequences share, so K is taken only
 * where its base is the chosen attack's. The targets stay the script's (the patch keeps one of them for a one-target attack). For running each enemy attack's effect
 * (tools/sweep.py's enemies set); the log says each time one was played. */
int port_scenario_enemy_cast(int abil, const unsigned char *bases, const int *seqs) {
    const int k=scenario_enemy_cast;
    if(!scenario.enabled || k<0 || abil<0 || abil>=0x12 || !seqs[k] || bases[k]!=bases[abil]) return abil;
    static unsigned n;
    if(n++<4 || n%16==0) port_log("scenario: enemy attack %d played (for %d), %u times\n",k,abil,n);
    return k;
}

/* cast=CMD,ABIL[,ACTOR[,TARGETS]]: (btl_setCmd's counted patch) a party member's Attack (ACTOR: of that character
 * only) queued as that command and ability (TARGETS: that target mask), as tools/scenario_command_probe.py does on the
 * host, so a spell's effect can be run on the 3DS build */
int port_scenario_cast(int actor, int *abil, int *targets) {
    if(!scenario.enabled || !scenario.cast_cmd || (scenario.cast_actor>=0 && actor!=scenario.cast_actor)) return 0;
    *abil=scenario.cast_abil;
    if(scenario.cast_targets) *targets=scenario.cast_targets;
    return scenario.cast_cmd;
}

/* blendtest=C: what a semi-transparent 15-bit textured polygon of colour C (each channel) leaves in the frame, for
 * every 5-bit value of the pixel under it (the row) and of its texel (the column), in each blending mode, the texels
 * with the mask bit (blended) and without (drawn as they are; C + 256: with the PS1's dithering on, as a field has
 * it; C + 4096: stretched as the swirl's; C + 32768: the texels uploaded, an ordinary texture; C + 512: the polygon setting the mask bit, as the swirl's do): 8 tables of 32 x 32 in the log, once, at VBlank 420 of
 * a field. The polygon is the field-to-battle swirl's (the frame on screen drawn into the next, GP0 2E, mode 0, colour
 * 0x98), which goes on for a second, each frame made from the one before: any difference in the arithmetic grows with
 * every frame of it. The same packets through whatever draws (the software rasteriser on the host, the PICA renderer on
 * a 3DS or in an emulator), so each one's arithmetic can be read and compared. The two framebuffers' top left corners
 * are drawn over for a frame. */
#include "gp0.h"
void psx_gpu_sync(void);
void port_scenario_vblank(unsigned vblank) {
    if(scenario.enabled && scenario_se>=0 && g_gameState) {
        if(vblank+30==scenario_se_at) { akao_stopMusicNow(); akao_stopAllSe(); }
        if(vblank==scenario_se_at) g_gameState->gameData->soundHook(SND_SE_PLAY,scenario_se,0,SND_PAN_CENTER,SND_VOL_MAX);
    }
    if(!scenario.enabled || !scenario_blendtest || vblank!=scenario_blendtest_at || !g_gameState) return;
    static u32 pk[16]; static u16 px[32*32];
    const u32 c=(u32)scenario_blendtest&255, col=c|c<<8|c<<16, dith=((u32)scenario_blendtest>>8&1)<<9;
    psx_gpu_sync();
    Gp0Saved saved;gp0_save(&saved);
#define BT_SEND(n) (pk[0]=(u32)(n)<<24|0xFFFFFF, DrawPrim(pk))
    if(scenario_blendtest&1024) { /* (+ 1024: the swirl's polygon once over the frames themselves, 255 x 223 from the buffer
                                   * at x 320 onto the one at x 0, mode 0: the texels, the pixels under and the result
                                   * written as files (bt_src, bt_dst, bt_out: 256 x 224 words each), for the PS1's
                                   * arithmetic to be worked from the first two and compared with the third) */
        u16 *buf=malloc(256*224*2);
        if(buf) {
#ifdef PORT_3DS
#define BT_DIR "sdmc:/3ds/ff9/dump/"
#else
#define BT_DIR "build/"
#endif
            static const char *const names[3]={BT_DIR "bt_src.bin",BT_DIR "bt_dst.bin",BT_DIR "bt_out.bin"};
            /* (+ 2048: the result alone. Reading the texels back first makes them the CPU's, and the polygon is then drawn
             * from a texture converted from them, not from the mirror: the two runs' files together, the frames the same) */
            for(int i=scenario_blendtest&2048?2:0;i<3;++i) {
                if(i==2) {
#ifndef PORT_3DS
                    if(scenario_blendtest&8192) { /* (+ 8192, the host: the texels and the pixels under from files, a 3DS run's
                                                   * bt_src and bt_dst as build/bt_in_src.bin and bt_in_dst.bin: the same input) */
                        static const char *const in[2]={"build/bt_in_src.bin","build/bt_in_dst.bin"};
                        for(int j=0;j<2;++j) { FILE *fi=fopen(in[j],"rb"); if(fi) { if(fread(buf,2,256*224,fi)==256*224) { RECT q={j?0:320,0,256,224}; LoadImage(&q,(u32 *)buf); DrawSync(0); } fclose(fi); } }
                    }
#endif
                    pk[1]=0xE3000000u; pk[2]=0xE4000000u|319|223u<<10; pk[3]=0xE5000000u; pk[4]=0xE6000000u|((u32)scenario_blendtest>>9&1); pk[5]=0xE1000000u|dith; BT_SEND(5);
                    if(scenario_blendtest&16384) { /* (+ 16384: stretched and turned, as the swirl's later frames') */
                        pk[1]=0x2E000000u|col; pk[2]=3|5u<<16; pk[3]=0; pk[4]=203|25u<<16; pk[5]=(5u|2u<<7)<<16|170; pk[6]=13|165u<<16; pk[7]=136u<<8; pk[8]=213|185u<<16; pk[9]=170|136u<<8; BT_SEND(9);
                    } else {
                    pk[1]=0x2E000000u|col; pk[2]=0; pk[3]=0; pk[4]=255; pk[5]=(5u|2u<<7)<<16|255; pk[6]=223u<<16; pk[7]=223u<<8; pk[8]=255|223u<<16; pk[9]=255|223u<<8; BT_SEND(9);
                    }
                    psx_gpu_sync();
                }
                RECT r={i==0?320:0,0,256,224};
                StoreImage(&r,(u32 *)buf);
                DrawSync(0);
                FILE *fp=fopen(names[i],"wb");
                if(fp) { fwrite(buf,2,256*224,fp); fclose(fp); }
            }
            free(buf);
            port_log("BT frame test written\n");
        }
        gp0_restore(&saved);
        return;
    }
    for(int masked=1;masked>=0;--masked) for(u32 abr=0;abr<4;++abr) {
        /* the texels: columns of 0..31 at (320,0), with or without the mask bit */
        pk[1]=0xE3000000u|320; pk[2]=0xE4000000u|639|223u<<10; pk[3]=0xE5000000u; pk[4]=0xE6000000u|(u32)masked; pk[5]=0xE1000000u; BT_SEND(5); /* (the strips undithered) */
        for(u32 x=0;x<32;++x) { pk[1]=0x60000000u|x<<3|x<<11|x<<19; pk[2]=(320+x); pk[3]=1|32u<<16; BT_SEND(3); }
        if(scenario_blendtest&32768) { /* (+ 32768: the texels uploaded, not drawn: a texture as any model's or effect's, converted
                                        * from VRAM, where the strips drawn above are a part of the frame sampled where it is) */
            static u16 tx[32*32];
            for(int i=0;i<32*32;++i) { const u32 x=(u32)i&31; tx[i]=(u16)(x|x<<5|x<<10|(masked?0x8000u:0)); }
            psx_gpu_sync();
            RECT q={320,0,32,32};
            LoadImage(&q,(u32 *)tx);
            DrawSync(0);
        }
        /* the pixels under: rows of 0..31 at (0,0), no mask bit */
        pk[1]=0xE3000000u; pk[2]=0xE4000000u|319|223u<<10; pk[3]=0xE5000000u; pk[4]=0xE6000000u; BT_SEND(4);
        for(u32 y=0;y<32;++y) { pk[1]=0x60000000u|y<<3|y<<11|y<<19; pk[2]=y<<16; pk[3]=32|1u<<16; BT_SEND(3); }
        const u32 tp=5|abr<<5|2u<<7;
        pk[1]=0xE1000000u|dith; pk[2]=0xE6000000u|((u32)scenario_blendtest>>9&1); BT_SEND(2);
        if(scenario_blendtest&4096) { /* (+ 4096: the polygon as the swirl's are, 34 x 24 texels over 40 x 28 pixels, at (3, 5): which texel each pixel takes) */
            pk[1]=0x2E000000u|col; pk[2]=3|5u<<16; pk[3]=0; pk[4]=43|5u<<16; pk[5]=tp<<16|34; pk[6]=3|33u<<16; pk[7]=24u<<8; pk[8]=43|33u<<16; pk[9]=34|24u<<8; BT_SEND(9);
        } else {
        pk[1]=0x2E000000u|col; pk[2]=0; pk[3]=0; pk[4]=32; pk[5]=tp<<16|32; pk[6]=32u<<16; pk[7]=32u<<8; pk[8]=32|32u<<16; pk[9]=32|32u<<8; BT_SEND(9);
        }
        psx_gpu_sync();
        RECT r={scenario_blendtest&4096?8:0,scenario_blendtest&4096?4:0,32,32};
        StoreImage(&r,(u32 *)px);
        DrawSync(0);
        for(int y=0;y<32;++y) {
            char line[80];
            for(int x=0;x<32;++x) { const unsigned v=px[y*32+x]&31; line[x*2]="0123456789abcdef"[v>>4]; line[x*2+1]="0123456789abcdef"[v&15]; }
            line[64]=0;
            port_log("BT c %u abr %u masked %d row %2d: %s\n",(unsigned)scenario_blendtest,(unsigned)abr,masked,y,line);
        }
    }
#undef BT_SEND
    gp0_restore(&saved);
}

/* a scenario is what runs (autosave.c: its own file, never the player's) */
int port_scenario_running(void) { return scenario.enabled; }

/* drive=: the buttons held while the player has control in each listed field (pad.c psx_pad_update): a test that
 * runs out of one field and straight back in, whatever the timing (a freeze on leaving a field and re-entering it) */
unsigned port_scenario_pad(void) {
    if(!scenario.enabled || !scenario.drive_n || !g_gameState || g_gameState->mode!=1 || !g_gameState->gameData || !g_evtState ||
       !g_evtState->controlEnabled) return 0;
    const int f=g_gameState->gameData->fieldId;
    static int last_f=-1, waited, wait; static unsigned lcg=12345;
    if(f!=last_f) { /* (another field: a new wait) */
        last_f=f, waited=0;
        lcg=lcg*1103515245u+12345u;
        wait=scenario.drive_wait_lo+(int)((lcg>>16)%(unsigned)(scenario.drive_wait_hi-scenario.drive_wait_lo+1));
    }
    if(waited<wait) { waited++; return 0; }
    for(int i=0;i<scenario.drive_n;i++) if(scenario.drive_field[i]==f) return scenario.drive_pad[i];
    return 0;
}
