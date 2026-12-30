"""生成 M8 动画加载器自动化验证用的最小合法测试资产（MD2/MD3/MD5/IQM/SMD）。"""
import math
import os
import struct

OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "assets", "models")
os.makedirs(OUT, exist_ok=True)


def fixed_str(s, n):
    b = s.encode("ascii")[: n - 1]
    return b + b"\0" * (n - len(b))


def gen_md2():
    num_xyz, num_tris, num_frames = 3, 1, 2
    skin_w, skin_h = 64, 64
    framesize = 24 + 16 + num_xyz * 4
    ofs_skins = 68
    ofs_st = ofs_skins + 64
    ofs_tris = ofs_st + num_xyz * 4
    ofs_frames = ofs_tris + num_tris * 12
    ofs_end = ofs_frames + num_frames * framesize
    hdr = struct.pack(
        "<17i", 0x32504449, 8, skin_w, skin_h, framesize, 1, num_xyz, num_tris,
        num_frames, 0, 0, ofs_skins, ofs_st, ofs_tris, ofs_frames, 0, ofs_end,
    )
    out = bytearray(hdr)
    out += fixed_str("textures/checker.png", 64)
    for s, t in [(0, 0), (32, 32), (64, 64)]:
        out += struct.pack("<2H", s, t)
    out += struct.pack("<6H", 0, 1, 2, 0, 1, 2)
    for fi, dx in enumerate([0.0, 2.0]):
        out += struct.pack("<6f", 1.0, 1.0, 1.0, dx, 0.0, 0.0)
        out += fixed_str("frame_%d" % fi, 16)
        for x, y, z in [(0, 0, 0), (1, 0, 0), (0, 1, 0)]:
            out += struct.pack("<4B", x, y, z, 0)
    out += struct.pack("<3f", 0.0, 0.0, 1.0) * 162
    with open(os.path.join(OUT, "test.md2"), "wb") as f:
        f.write(out)


def gen_md3():
    num_frames, num_surfaces, num_tags = 2, 2, 1
    ofs_surfaces = 100
    surface_size = 104 + 64 + 3 * 8 + 12 + 2 * 3 * 8  # 252
    ofs_tags = ofs_surfaces + num_surfaces * surface_size
    ofs_end = ofs_tags + num_frames * num_tags * 100
    hdr = bytearray(struct.pack("<2i", 0x33504449, 15))
    hdr += fixed_str("md3_test", 64)
    hdr += struct.pack("<7i", num_surfaces, num_tags, num_frames, 1,
                       ofs_surfaces, ofs_tags, ofs_end)
    assert len(hdr) == 100

    out = bytearray(hdr)
    for si, name in enumerate(["head", "body"]):
        sh = bytearray(struct.pack("<i", 0x33504449))
        sh += fixed_str(name, 64)
        sh += struct.pack("<9i", num_frames, 1, 3, 1, 88, 0, 64, 100, 148)
        assert len(sh) == 104
        out += sh

    for si, shader in enumerate(["textures/checker.png", "textures/body.png"]):
        data = bytearray()
        data += fixed_str(shader, 64)
        for u, v in [(0.0, 0.0), (1.0, 0.0), (0.5, 1.0)]:
            data += struct.pack("<2f", u, v)
        data += struct.pack("<3i", 0, 1, 2)
        for fi, dx in enumerate([si * 2.0, si * 2.0 + 2.0]):
            for x, y, z in [(0, 0, 0), (1, 0, 0), (0, 1, 0)]:
                data += struct.pack("<4h", int((x + dx) * 64), int(y * 64),
                                    int(z * 64), 0x7F7F)
        assert len(data) == 148
        out += data

    for fi, dx in enumerate([0.0, 4.0]):
        tag = bytearray(fixed_str("tag_weapon", 64))
        tag += struct.pack("<9f", dx, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0)
        assert len(tag) == 100
        out += tag
    assert len(out) == ofs_end
    with open(os.path.join(OUT, "test.md3"), "wb") as f:
        f.write(out)


def gen_md5():
    mesh = """MD5Version 10
commandline "octa test"

numJoints 2
numMeshes 1

joints {
  "root" -1 ( 0 0 0 ) ( 0 0 0 1 )
  "arm" 0 ( 1 0 0 ) ( 0 0 0 1 )
}
mesh {
  shader "textures/checker.png"
  numverts 3
  vert 0 ( 0 0 ) 0 1
  vert 1 ( 1 0 ) 1 1
  vert 2 ( 0.5 1 ) 2 2
  numtris 1
  tri 0 0 1 2
  numweights 4
  weight 0 0 1.0 ( 0 0 0 )
  weight 1 1 1.0 ( 2 0 0 )
  weight 2 0 0.5 ( 1 2 0 )
  weight 3 1 0.5 ( 1 2 0 )
}
"""
    anim = """MD5Version 10
commandline "octa test"

numFrames 2
numJoints 2
frameRate 24
numAnimatedComponents 3

hierarchy {
  "root" -1 0 0
  "arm" 0 7 0
}
bounds {
  ( 0 0 0 ) ( 4 2 0 )
  ( 0 0 0 ) ( 4 2 0 )
}
baseframe {
  ( 0 0 0 ) ( 0 0 0 1 )
  ( 1 0 0 ) ( 0 0 0 1 )
}
frame 0 {
  1 0 0
}
frame 1 {
  3 1 0
}
"""
    with open(os.path.join(OUT, "test.md5mesh"), "w", encoding="ascii") as f:
        f.write(mesh)
    with open(os.path.join(OUT, "test.md5anim"), "w", encoding="ascii") as f:
        f.write(anim)
    with open(os.path.join(OUT, "test.md5"), "w", encoding="ascii") as f:
        f.write(mesh + anim)


def gen_iqm():
    text = bytearray()
    names = ["", "root", "arm", "checker", "wave"]
    for n in names:
        text += n.encode("ascii") + b"\0"
    # text offsets
    off_root, off_arm, off_tex, off_wave = 1, 6, 10, 18

    ofs_text = 128
    ofs_meshes = ofs_text + len(text)
    ofs_vertexarrays = ofs_meshes + 24
    vertex_data = bytearray()
    for pos, uv, nrm, bi, bw in [
        ((0, 0, 0), (0, 0), (0, 0, 1), (0, 0, 0, 0), (255, 0, 0, 0)),
        ((1, 0, 0), (1, 0), (0, 0, 1), (1, 0, 0, 0), (255, 0, 0, 0)),
        ((0.5, 2, 0), (0.5, 1), (0, 0, 1), (0, 1, 0, 0), (128, 127, 0, 0)),
    ]:
        vertex_data += struct.pack("<3f", *pos)
    for uv in [(0, 0), (1, 0), (0.5, 1)]:
        vertex_data += struct.pack("<2f", *uv)
    for nrm in [(0, 0, 1)] * 3:
        vertex_data += struct.pack("<3f", *nrm)
    for bi in [(0, 0, 0, 0), (1, 0, 0, 0), (0, 1, 0, 0)]:
        vertex_data += struct.pack("<4B", *bi)
    for bw in [(255, 0, 0, 0), (255, 0, 0, 0), (128, 127, 0, 0)]:
        vertex_data += struct.pack("<4B", *bw)

    va_base = ofs_vertexarrays + 5 * 16
    ofs_pos = va_base
    ofs_uv = ofs_pos + 3 * 12
    ofs_norm = ofs_uv + 3 * 8
    ofs_bi = ofs_norm + 3 * 12
    ofs_bw = ofs_bi + 3 * 4
    ofs_tris = ofs_bw + 3 * 4
    ofs_joints = ofs_tris + 12
    ofs_poses = ofs_joints + 2 * 48
    ofs_anims = ofs_poses + 2 * 44
    ofs_frames = ofs_anims + 20
    filesize = ofs_frames + 2 * 12 * 2

    hdr = bytearray(fixed_str("INTERQUAKEMODEL", 16))
    hdr += struct.pack("<28I", 2, filesize, 0,
                       len(text), ofs_text,
                       1, ofs_meshes,
                       5, 3, ofs_vertexarrays,
                       1, ofs_tris, 0,
                       2, ofs_joints,
                       2, ofs_poses,
                       1, ofs_anims,
                       2, 12, ofs_frames,
                       0, 0, 0, 0, 0, 0)
    assert len(hdr) == 128

    out = bytearray(hdr)
    out += text
    # mesh: name, material, first_vertex, num_vertexes, first_triangle, num_triangles
    out += struct.pack("<6I", 0, off_tex, 0, 3, 0, 1)
    # vertexarrays: type, flags, offset, size
    # position f32x3, texcoord f32x2, normal f32x3, blendindices u8x4, blendweights u8x4 norm
    out += struct.pack("<4I", 0, 0, ofs_pos, 3)
    out += struct.pack("<4I", 1, 0, ofs_uv, 2)
    out += struct.pack("<4I", 2, 0, ofs_norm, 3)
    out += struct.pack("<4I", 6, 4 | 1, ofs_bi, 4)
    out += struct.pack("<4I", 7, 4 | 1 | 8, ofs_bw, 4)
    out += vertex_data
    out += struct.pack("<3I", 0, 1, 2)
    # joints: name, parent, translate[3], rotate[4], scale[3]
    out += struct.pack("<I i 3f 4f 3f", off_root, -1, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1)
    out += struct.pack("<I i 3f 4f 3f", off_arm, 0, 0.5, 0, 0, 0, 0, 0, 1, 1, 1, 1)
    # poses: parent, translate[3], rotate[4], scale[3]
    out += struct.pack("<i 3f 4f 3f", -1, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1)
    out += struct.pack("<i 3f 4f 3f", 0, 0.5, 0, 0, 0, 0, 0, 1, 1, 1, 1)
    # anim: name, first_frame, num_frames, framerate, flags
    out += struct.pack("<I I I f I", off_wave, 0, 2, 24.0, 0)
    for arm_x, arm_y in [(0.5, 0.0), (0.75, 0.25)]:
        for v in [0, 0, 0, 0, 0, 0, arm_x, arm_y, 0, 0, 0, 0]:
            out += struct.pack("<h", int(round(v * 32767)))
    assert len(out) == filesize
    with open(os.path.join(OUT, "test.iqm"), "wb") as f:
        f.write(out)


def gen_smd():
    smd = """version 1
name "smd_test"
nodes
0 "root" -1
1 "arm" 0
end
skeleton
time 0
0 0 0 0 0 0 0
1 1 0 0 0 0 0
time 1
0 0 0 0 0 0 0
1 3 1 0 0 0 0
end
triangles
textures/checker.png
0
0 0 0 0 0 0 0 0 0 1 0 1.0
1 1 0 1 0 0 0 0 0 1 1 1.0
2 0.5 1 0.5 2 0 0 0 1 2 0 0.5 1 0.5
end
"""
    with open(os.path.join(OUT, "test.smd"), "w", encoding="ascii") as f:
        f.write(smd)


if __name__ == "__main__":
    gen_md2()
    gen_md3()
    gen_md5()
    gen_iqm()
    gen_smd()
    print("generated animation test assets in", OUT)
