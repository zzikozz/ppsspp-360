import base64,sys
from pathlib import Path
b=Path(r'C:\Users\zakar\Desktop\ppsspp-xsdk\tmp_b64.txt').read_text(encoding='ascii').strip()
Path(r'C:\Users\zakar\Desktop\ppsspp-xsdk\Common\GPU\Vulkan4Xenon\thin3d_v4x.cpp').write_bytes(base64.b64decode(b))
print('ok')
