import pefile, sys, math, collections
pe = pefile.PE(sys.argv[1])
fh=pe.FILE_HEADER; oh=pe.OPTIONAL_HEADER
print("Machine", hex(fh.Machine), "TimeDateStamp", fh.TimeDateStamp, "ImageBase", hex(oh.ImageBase), "Entry", hex(oh.AddressOfEntryPoint))
print("Subsystem", oh.Subsystem, "DllChar", hex(oh.DllCharacteristics), "SizeOfImage", hex(oh.SizeOfImage))
import datetime; print(datetime.datetime.fromtimestamp(fh.TimeDateStamp, datetime.timezone.utc))
for s in pe.sections:
    print(f"{s.Name.rstrip(b'\0').decode():10} va={s.VirtualAddress:#x} vs={s.Misc_VirtualSize:#x} raw={s.SizeOfRawData:#x} ent={s.get_entropy():.2f} ch={s.Characteristics:#x}")
tot=0
for e in pe.DIRECTORY_ENTRY_IMPORT:
    n=len(e.imports); tot+=n
    print(f"{e.dll.decode():40} {n}")
print("total imports", tot)
print("TLS", hasattr(pe,'DIRECTORY_ENTRY_TLS'))
d=pe.OPTIONAL_HEADER.DATA_DIRECTORY
for i,x in enumerate(d): 
    if x.Size: print(pefile.DIRECTORY_ENTRY.get(i,i), hex(x.VirtualAddress), hex(x.Size))
if hasattr(pe,'DIRECTORY_ENTRY_EXPORT'):
    print("exports", len(pe.DIRECTORY_ENTRY_EXPORT.symbols))
# exception dir count = functions
ex=d[3]; print("pdata functions approx", ex.Size//12)
