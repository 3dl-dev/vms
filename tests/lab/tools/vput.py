# vput.py -- runs INSIDE a lab pod: FTP text files to a real VAX node's
# SYS$LOGIN as SYSTEM (the lab test account). Used by stage_rmhold.sh.
#   python3 vput.py <vax-ip> <local>[=<remote>] ...
import ftplib, os, sys

host = sys.argv[1]
ftp = ftplib.FTP(host, timeout=60)
# LOCAL PATCH (vms-9676, uncommitted, disclosed in the capture README): the
# vms-aa2-rotated SYSTEM password is staged next to this script as .pw by the
# fire driver; never hardcode or argv-pass it.
_pw = 'system'
for _p in ('/lab/run-ci6evac/.pw',):
    if os.path.exists(_p):
        with open(_p) as _f:
            _pw = _f.read().strip() or _pw
ftp.login('SYSTEM', _pw)
for p in sys.argv[2:]:
    loc, _, rem = p.partition('=')
    with open(loc, 'rb') as f:
        ftp.storlines('STOR ' + (rem or os.path.basename(loc)), f)
    print('put', loc, '->', rem or os.path.basename(loc))
ftp.quit()
