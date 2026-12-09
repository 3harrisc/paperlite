"""Make test PDFs for preview_smoke.exe: python make_samples.py <folder>"""

import os
import sys

import pymupdf

out = sys.argv[1]
os.makedirs(out, exist_ok=True)

doc = pymupdf.open()
for n in range(3):
    page = doc.new_page()
    page.draw_rect(pymupdf.Rect(72, 72, 520, 300), color=(0, 0, 0), fill=(0.1, 0.1, 0.15))
    page.insert_text((72, 360), f"PaperLite preview test - page {n + 1}", fontsize=28)
    for line in range(20):
        page.insert_text((72, 400 + line * 18), "The quick brown fox jumps over the lazy dog.", fontsize=12)
doc.save(os.path.join(out, "sample.pdf"))

locked = pymupdf.open()
locked.new_page().insert_text((72, 72), "secret", fontsize=20)
locked.save(os.path.join(out, "locked.pdf"), encryption=pymupdf.PDF_ENCRYPT_AES_256, user_pw="pw", owner_pw="owner")

with open(os.path.join(out, "broken.pdf"), "wb") as f:
    f.write(b"%PDF-1.7\nthis is not really a PDF\n" + os.urandom(2048))
print("samples written to", out)
