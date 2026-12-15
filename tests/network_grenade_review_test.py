from pathlib import Path
import subprocess, tempfile
root=Path(__file__).resolve().parents[1]
s=(root/'src/network.c').read_text(); a=s.index('void read_PacketGrenade('); b=s.index('void read_PacketSetHP(',a)
harness=r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "netfloat.h"
#define log_warn(...) ((void)0)
#define PLAYERS_MAX 256
struct PacketGrenade { unsigned char player_id; float fuse_length,x,y,z,vx,vy,vz; };
struct {int team;} players[256];
struct V {float x,y,z;};
struct Grenade {int team,owner_id,acid,head,rocket;float fuse_length;struct V pos,velocity;};
#define GRENADE_ROCKET_RANGE 300.0F
#define GRENADE_ROCKET_SPEED 60.0F
#define GRENADE_ROCKET_GRAVITY 0.138F
#define GRENADE_THROWER_BOSS_BOLT 254
#define GRENADE_THROWER_BOSS_HEAD 255
#define TEAM_2 1
unsigned char zombie_team = 255;
int player_team_is_zombie(unsigned char team){return team==zombie_team;}
int count; struct Grenade last;
void grenade_add(struct Grenade* g){count++;last=*g;}
''' + s[a:b] + r'''
int main(void){
 struct PacketGrenade p={1,3,1,2,3,0.1,0.2,0.3};
 read_PacketGrenade(&p,sizeof p);assert(count==1 && last.pos.y==60);
 assert(last.acid==0 && last.head==0);
 p.x=NAN;read_PacketGrenade(&p,sizeof p);assert(count==1); p.x=0;
 p.vz=INFINITY;read_PacketGrenade(&p,sizeof p);assert(count==1);p.vz=1e30f;read_PacketGrenade(&p,sizeof p);assert(count==1);
 p.vz=0;p.fuse_length=INFINITY;read_PacketGrenade(&p,sizeof p);assert(count==1);
 /* The Tower Defense projectiles: the boss's bolt flies acid, its
    fury's head throws the boomer's head, and a zombie-team thrower's
    breath reads acid by its team. */
 p.fuse_length=3;
 p.player_id=254;read_PacketGrenade(&p,sizeof p);
 assert(count==2 && last.acid==1 && last.head==0 && last.team==1);
 p.player_id=255;read_PacketGrenade(&p,sizeof p);
 assert(count==3 && last.acid==0 && last.head==1 && last.team==1);
 zombie_team=0;p.player_id=1;read_PacketGrenade(&p,sizeof p);
 assert(count==4 && last.acid==1 && last.head==0);
 puts("network grenade validation passed");
}
'''
with tempfile.TemporaryDirectory() as d:
 p=Path(d);(p/'test.c').write_text(harness)
 subprocess.run(['cc','-std=c11','-fsanitize=undefined,float-cast-overflow','-fno-sanitize-recover=all','-I',str(root/'src'),str(p/'test.c'),'-lm','-o',str(p/'test')],check=True)
 subprocess.run([str(p/'test')],check=True)
