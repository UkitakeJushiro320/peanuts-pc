"""Refresh the original port inventory from a supplied Git tree."""
from pathlib import Path
import re
import subprocess
import sys

base = sys.argv[1] if len(sys.argv) > 1 else 'a5ff1590ba4fad0fc6ee1cd441515acfa7c36e8c'
paths = subprocess.check_output(['git', 'ls-tree', '-rz', '--name-only', base]).decode().split('\0')[:-1]
rules = {
    'Android': rb'\b(?:JNIEnv|JavaVM|ANativeWindow|AAudio\w*|AAssetManager|AHardwareBuffer|__android_log_\w+|__BIONIC__)\b|#include\s*[<"](?:android/|jni.h)',
    'VM/signal': rb'\b(?:mmap|mprotect|munmap|sigaction|sigaltstack|sigsetjmp|ucontext_t)\b',
    'POSIX': rb'#include\s*<(?:unistd|pthread|sys/(?:socket|time)|dlfcn)\.h>|\bpthread_\w+',
    'ARM': rb'__aarch64__|arm_neon.h|\b(?:CS_ARCH_ARM64|ARM64_INS_\w+|TPIDR_EL0|__arm64__)\b|\b(?:blr|stp|ldp)\s+x\d+',
}
rows = []
for path in paths:
    data = Path(path).read_bytes()
    flags = [key for key, pattern in rules.items() if b'\0' not in data and re.search(pattern, data)]
    if path.startswith(('android/', 'dm/host/android/', 'dm/third_party/libadrenotools/')) or path.endswith('_android.c'):
        group = 'Android-Only to Replace'
    elif path in ('dm/host/entry.S', 'dm/host/thread.c', 'dm/host/loader.c', 'dm/host/hle_guestthread.c') or re.search(r'^dm/tools/(patch_nso|nso_(asm|code|match)|rewrite_pool|sdk_patches|rewriter_equiv)', path) or 'ARM' in flags or 'aarch64' in path or 'arm64' in path:
        group = 'ARM64-Specific'
    elif 'Android' in flags or path in ('dm/host/crash.c', 'dm/host/probe.c'):
        group = 'Android-Only to Replace'
    else:
        group = 'Reusable Core'
    rows.append(f'{group}\t{path}\t{", ".join(flags) or "-"}')
report = Path('docs/PC_PORT_AUDIT.md')
intro = report.read_text().split('<!-- inventory -->')[0]
report.write_text(intro + '<!-- inventory -->\n```tsv\nDisposition\tPath\tReview markers\n' + '\n'.join(rows) + '\n```\n')
