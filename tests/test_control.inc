
/* End-to-end tests of the OS control service, boot config grammar and CPU pairs; included here to reuse the NOR/payload harness. */
static uint32_t ctl_test_caps;
static sly_topology_t prepared;
static uint32_t test_caps(void){return ctl_test_caps;}
static int test_prepare(sly_topology_t t){prepared=t;return SLY_OK;}
static sly_control_request_t request(unsigned action){sly_control_request_t q={0};q.version=1;q.size=sizeof q;q.action=action;return q;}
static void submit_reboot(void*v){sly_control_reboot(&sim_port,v);}
static void test_control_ext(void){
 printf("Komorebi: GRUB grammar, OS control, stable IDs, CPU pairs, fault injection\n");
 sim_reset();sim_port.arch=SLY_ARCH_ARM;sim_boot.capabilities=test_caps;sim_boot.prepare_topology=test_prepare;
 ctl_test_caps=SLY_CAP_CONTROL|SLY_CAP_CONFIG|SLY_CAP_ARM|SLY_CAP_RAM|SLY_CAP_XIP;
 const char*cfg="set default=mainos\nset timeout=5\nmenuentry mainos \"Main OS\" {\n slot ab\n topology arm arm\n args init=/sbin/init\n}\nmenuentry rescue \"Recovery\" {\n slot g\n}\n";
 sly_config_t c;char err[128];
 CHECK(sly_config_parse(&sim_port,cfg,strlen(cfg),&c,err,sizeof err)==SLY_OK&&!c.errors&&c.n==2&&c.def==0&&c.timeout_s==5&&!strcmp(c.e[0].args,"init=/sbin/init"),"GRUB config preserves title, order and args");
 CHECK(sly_config_validate_save(&sim_port,cfg,strlen(cfg),err,sizeof err)==SLY_OK,"strict config save");
 const char*bad[]={"menuentry x \"X\" {\nslot a\n", "menuentry x \"X\" {\nmenuentry y \"Y\" {\n}\n}\n", "menuentry x \"X\" {\nslot a\n}\nmenuentry x \"Again\" {\nslot b\n}\n", "set default=no-such-entry\nmenuentry x \"X\" {\nslot a\n}\n", "menuentry x \"X\" {\nslot a\ntopology arm riscv\n}\n", "menuentry x \"X\" {\nslot a\nexec arbitrary\n}\n"};
 uint32_t ops=sim.ops;
 for(unsigned i=0;i<sizeof bad/sizeof bad[0];i++)CHECK(sly_config_validate_save(&sim_port,bad[i],strlen(bad[i]),err,sizeof err)!=SLY_OK,"invalid config %u refused",i);
 CHECK(sim.ops==ops,"invalid config performs zero writes");
 sly_config_load(&sim_port,&c);CHECK(c.n==2&&!strcmp(c.e[c.def].name,"mainos"),"invalid save leaves prior config");
 CHECK(sly_config_set_default(&sim_port,"rescue")==SLY_OK,"change default by name");
 sly_config_load(&sim_port,&c);CHECK(!strcmp(c.e[c.def].name,"rescue")&&!strcmp(c.e[0].args,"init=/sbin/init"),"default edit preserves entries");
 CHECK(sly_config_validate_save(&sim_port,"entry a\nslot a",14,err,sizeof err)==SLY_OK&&sly_config_set_default(&sim_port,"a")==SLY_OK,"editor accepts final line without newline");
 CHECK(sly_config_validate_save(&sim_port,cfg,strlen(cfg),err,sizeof err)==SLY_OK,"restore config");
 sly_control_request_t q=request(SLY_CONTROL_ENTRY);strcpy(q.entry,"mainos");q.topology=(sly_topology_t){SLY_ARCH_ARM,SLY_ARCH_RISCV,0};
 ops=sim.ops;CHECK(sly_control_submit(&sim_port,&q)==SLY_E_UNSUPP&&sim.ops==ops,"M0 rejects mixed profile before writing");
 q.topology=(sly_topology_t){0};strcpy(q.entry,"missing");CHECK(sly_control_submit(&sim_port,&q)==SLY_E_BADARG&&sim.ops==ops,"missing entry cannot reboot or write");
 q=request(SLY_CONTROL_CONFIG);CHECK(sly_control_submit(&sim_port,&q)==SLY_OK,"queue config mode");
 sly_bcl_t b;sly_bcl_load(&b,&sim_port);sly_slot_info_t info[SLY_MAX_SLOTS];sly_plan_t plan;sly_config_load(&sim_port,&c);
 sly_decide(&sim_port,&b,&c,info,0,&plan);CHECK(plan.choice.config_mode&&plan.choice.want_menu&&plan.base.request==SLY_REQ_NONE,"config request opens shell even without an image");
 sly_bcl_commit(&b,&plan.base);sly_decide(&sim_port,&b,&c,info,0,&plan);CHECK(!plan.choice.config_mode,"request consumed exactly once");
 b.cur.request=SLY_REQ_CONTROL;memset(b.cur.reserved,0,sizeof b.cur.reserved);sly_bcl_commit(&b,&b.cur);sly_decide(&sim_port,&b,&c,info,0,&plan);
 CHECK(plan.choice.config_mode&&plan.choice.control_error==SLY_E_CORRUPT&&plan.base.request==SLY_REQ_NONE,"unknown control extension fails into config shell");
 install_raw(SLY_SLOT_A,"MainOS",SLY_VERSION(1,0,0),1,9,5000);install_raw(SLY_SLOT_GOLDEN,"rescue",SLY_VERSION(1,0,0),0,10,4000);
 q=request(SLY_CONTROL_ENTRY);strcpy(q.entry,"mainos");strcpy(q.args,"init=/sbin/init test=1");CHECK(sly_control_submit(&sim_port,&q)==SLY_OK,"queue named entry");
 const char*reordered="default rescue\nentry rescue\nslot g\nentry mainos\nslot ab\n";
 CHECK(sly_config_validate_save(&sim_port,reordered,strlen(reordered),err,sizeof err)==SLY_OK,"reorder menu after request");
 CHECK(boot()==SLY_SLOT_A&&log_now().last_entry==1,"pending named request survives entry reorder");
 CHECK(prepared.core0==SLY_ARCH_ARM&&prepared.core1==SLY_ARCH_ARM,"homogeneous pair prepared before launch");
 // Mixed Arm/RISC-V: resolve primary from image, leave secondary to OS startup.
 ctl_test_caps|=SLY_CAP_RISCV|SLY_CAP_MIXED|SLY_CAP_ARCH_SWITCH;
 q=request(SLY_CONTROL_ENTRY);strcpy(q.entry,"mainos");q.topology=(sly_topology_t){SLY_ARCH_ARM,SLY_ARCH_RISCV,0};
 CHECK(sly_control_submit(&sim_port,&q)==SLY_OK&&boot()==SLY_SLOT_A&&prepared.core1==SLY_ARCH_RISCV,"mixed pair reaches launch");
 // Reboot into the RISC-V half first, retaining the mixed request and command line.
 make_payload(11,6000);sly_image_hdr_t rv=make_header_ex("RV",SLY_VERSION(1,0,0),0,6000,0,SLY_ARCH_RISCV,SLY_LOAD_CHAIN,0,0);put_image(3,&rv);
 const char*rv_cfg="entry rv\nslot c\nentry mainos\nslot ab\n";sly_config_validate_save(&sim_port,rv_cfg,strlen(rv_cfg),err,sizeof err);
 sim.universal=true;q=request(SLY_CONTROL_ENTRY);strcpy(q.entry,"rv");strcpy(q.args,"mixed=yes");q.topology=(sly_topology_t){SLY_ARCH_RISCV,SLY_ARCH_ARM,0};
 CHECK(sly_control_submit(&sim_port,&q)==SLY_OK&&sim_power_on()==SIM_REBOOT&&sim.arch==SLY_ARCH_RISCV,"mixed primary change performs loader handover");
 CHECK(log_now().request==SLY_REQ_CONTROL&&!strcmp(log_now().args,"mixed=yes"),"handover retains extended request");
 CHECK(boot()==3&&prepared.core0==SLY_ARCH_RISCV&&prepared.core1==SLY_ARCH_ARM,"other loader half applies exact mixed pair");
 // New API negotiation: an old/absent handoff must not write a Komorebi command.
 sly_client_init(&sim_port);ops=sim.ops;q=request(SLY_CONTROL_MENU);CHECK(sly_client_control(&q,false)==SLY_E_UNSUPP&&sim.ops==ops,"new control refuses missing capability negotiation");
 CHECK(sly_client_set_config(cfg,strlen(cfg),err,sizeof err)==SLY_E_UNSUPP&&sly_client_set_default("rv")==SLY_E_UNSUPP&&sim.ops==ops,"config writes also require new loader negotiation");
 // A real RAM launch produces a capability-bearing handoff, allowing identity
 // adoption without physical XIP mapping and preserving existing confirmation.
 make_payload(17,6000);sly_image_hdr_t rh=make_header_ex("ram-os",SLY_VERSION(1,0,0),1,6000,0,SLY_ARCH_RISCV,SLY_LOAD_RAM,SIM_RAM_BASE,SIM_RAM_BASE+0x18000);put_image(SLY_SLOT_A,&rh);
 const char*ramcfg="entry ram\nslot ab\n";sly_config_validate_save(&sim_port,ramcfg,strlen(ramcfg),err,sizeof err);
 CHECK(boot()==SLY_SLOT_A&&sim.booted_ram,"RAM image launches with Komorebi handoff");
 sim.self_slot=SLY_SLOT_NONE;sly_client_init(&sim_port);volatile sly_handoff_t *hh=(volatile sly_handoff_t*)(sim_ram+0x18000);sly_client_set_handoff(hh);
 CHECK(sly_client_handoff()!=NULL&&(sly_client_capabilities()&SLY_CAP_MIXED)&&sly_client_handoff()->slot==SLY_SLOT_A,"RAM identity and capability negotiation validated against boot record");
 CHECK(sly_client_confirm()==SLY_OK&&log_now().slot[SLY_SLOT_A].state==SLY_ST_GOOD,"RAM OS can confirm its own trial");
 q=request(SLY_CONTROL_CONFIG);CHECK(sly_client_control(&q,false)==SLY_OK,"negotiated client queues control");
 // Atomicity: every interrupted request update recovers either old or new request.
 sim.arch=SLY_ARCH_ARM;sim_port.arch=SLY_ARCH_ARM;
 q=request(SLY_CONTROL_MENU);sly_control_submit(&sim_port,&q);
 static uint8_t saved[SIM_FLASH_SIZE];memcpy(saved,sim_flash,sizeof saved);
 q=request(SLY_CONTROL_CONFIG);sim.cut_at=0;ops=sim.ops;sly_control_submit(&sim_port,&q);uint32_t count=sim.ops-ops;
 for(uint32_t cut=1;cut<=count;cut++){memcpy(sim_flash,saved,sizeof saved);sim.ops=0;sim.cut_at=cut;sim_guard(submit_reboot,&q);sim.cut_at=0;sly_bcl_load(&b,&sim_port);sly_topology_t top;int action=-1;sly_config_load(&sim_port,&c);int rc=sly_control_consume(&sim_port,&b.cur,&c,&top,&action);CHECK(rc==1&&(action==SLY_CONTROL_MENU||action==SLY_CONTROL_CONFIG),"request power cut %lu recovers old or new",(unsigned long)cut);}
 memcpy(sim_flash,saved,sizeof saved);sim.fail_writes=true;CHECK(sim_guard(submit_reboot,&q)!=SIM_REBOOT,"failed request commit never reboots");sim.fail_writes=false;
 CHECK(sizeof(sly_handoff_t)==SLY_HANDOFF_V2_SIZE&&offsetof(sly_handoff_t,crc)==156&&SLY_HANDOFF_V1_SIZE==160&&sizeof(sly_bcl_rec_t)==256,"legacy disk layout and the v1 handoff prefix retained");
 sim_boot.capabilities=NULL;sim_boot.prepare_topology=NULL;sim_reset();
}
