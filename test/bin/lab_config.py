"""
Read the lab configuration file used by the test helpers.

The file is a shell-style list of KEY=VALUE lines (it is also sourced by
kstest_run.sh). The default is ../local_hosts.conf relative to this
directory; set KSTEST_CONF to use another file. See
../sample_local_hosts.conf for the keys.

Keys for a named host (an Amiga or a KVM) are written as <host>_<KEY>,
with any character of the host name that is not a letter, digit or
underscore replaced by "_": spider1_USER, myamiga1_ACCESS, my_kvm_PASS (for my-kvm).
"""
import os
import re

DEFAULT = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                       '..', 'local_hosts.conf')


def conf_path():
    return os.environ.get('KSTEST_CONF', DEFAULT)


def load(path=None):
    """Return the configuration as a dict; empty if the file is missing."""
    path = path or conf_path()
    conf = {}
    try:
        lines = open(path).read().splitlines()
    except OSError:
        return conf
    for line in lines:
        line = line.strip()
        if not line or line.startswith('#') or '=' not in line:
            continue
        key, _, val = line.partition('=')
        val = val.strip()
        if len(val) >= 2 and val[0] == val[-1] and val[0] in '"\'':
            val = val[1:-1]
        conf[key.strip()] = os.path.expandvars(os.path.expanduser(val))
    return conf


def host_key(host, key):
    return re.sub(r'\W', '_', host) + '_' + key


def get(host, key, default=None, conf=None):
    """Return <host>_<key> from the configuration, or default."""
    conf = load() if conf is None else conf
    return conf.get(host_key(host, key), default)
