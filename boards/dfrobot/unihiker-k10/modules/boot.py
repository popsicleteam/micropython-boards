import binascii
import gc

import blerepl
import machine
import macutils
from autostart import autostart

mac_bytes = machine.unique_id()
mac_str = binascii.hexlify(mac_bytes, ":").decode()
mac_name = macutils.shorten(mac_str).upper()

blerepl.start(mac_name)
gc.collect()

# autostart()
