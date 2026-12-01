#!/usr/bin/env python3
import os,subprocess,shutil,tempfile,sys
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1];out=Path(tempfile.gettempdir())/'mimiboot-mu';out.mkdir(exist_ok=True)
cc=os.environ.get('HOST_CC') or shutil.which('clang') or shutil.which('gcc') or 'C:/Program Files/LLVM/bin/clang.exe'
with (ROOT/'tests/gen_signed.h').open('w') as f:subprocess.run([sys.executable,'tests/gen_signed.py'],cwd=ROOT,check=True,stdout=f)
sys.path.insert(0,str(ROOT/'tools'))
from mu import kbuild
KERNEL = kbuild.sources("boot", {"KERNEL_FULL"})
src=list(KERNEL)+['client/sly_client.c','client/sly_ctl.c','tests/sim_port.c','tests/test_crypto.c','tests/test_mimiboot.c']
exe=out/('mimiboot_tests.exe' if os.name=='nt' else 'mimiboot_tests')
subprocess.run([cc,'-std=c11','-O1','-g','-Wall','-Wextra','-Werror','-Wno-misleading-indentation','-D_CRT_SECURE_NO_WARNINGS','-DCONFIG_ECDSA=1','-DCONFIG_SMP=1','-DCONFIG_ENCRYPTED_IMAGES=1','-DCONFIG_REVOKE=1','-DCONFIG_BOOT_RECORD=1','-DCONFIG_LMS=1','-DSLY_SHA256_STATS','-I.','-Iinclude',*src,'-o',str(exe)],cwd=ROOT,check=True)
subprocess.run([str(exe)],cwd=ROOT,check=True)
# the console lock: the same core built with CONFIG_CONSOLE_AUTH
exe2=out/('mimiboot_auth.exe' if os.name=='nt' else 'mimiboot_auth')
src2=[s for s in src if not s.startswith('tests/test_') and not s.startswith('client/')]+['tests/test_auth.c']
subprocess.run([cc,'-std=c11','-O1','-g','-Wall','-Wextra','-Werror','-Wno-misleading-indentation','-D_CRT_SECURE_NO_WARNINGS','-DCONFIG_CONSOLE_AUTH=1','-DCONFIG_CFG_SIGNED=1','-DCONFIG_SMP=1','-I.','-Iinclude',*src2,'-o',str(exe2)],cwd=ROOT,check=True)
subprocess.run([str(exe2)],cwd=ROOT,check=True)
