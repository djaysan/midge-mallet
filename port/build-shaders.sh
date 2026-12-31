#!/usr/bin/env bash
# Turns the engine's shaders into OpenGL 4.3 ones: gen/rr_glsl.h, compiled into the program. The game has none of its own.
# Run on the Mac: bash port/build-shaders.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$ROOT/port/gen"
python3 - "$ROOT" <<'PY'
import os, re, sys
root = sys.argv[1]
render = root + '/nativeshvc/src/render/shaders/'
engine = root + '/nativeshvc/src/engine/shaders/'
out = root + '/port/gen/'

# the programs in rr.h's order, as the engine's own build.sh lists them
listed = re.search(r'^programs="(.*)"$', open(render + 'build.sh').read(), re.M).group(1).split()
listed = [p.replace('$engine/', engine).replace('$here/', render) for p in listed]
assert len(listed) == 36, len(listed)
listed = listed[:23]           # past them: the television filter's (rr.h), which this renderer does not have

def source(text):
    """the includes put in place"""
    return re.sub(r'^#include "([\w.]+)"[^\n]*$', lambda m: source(open(engine + m.group(1)).read()), text, flags=re.M)

def desktop(text, define=''):
    """Vulkan's GLSL as OpenGL 4.3's"""
    text = re.sub(r'^#extension GL_GOOGLE_include_directive[^\n]*\n', '', source(text), flags=re.M)
    text = text.replace('gl_VertexIndex', 'gl_VertexID').replace('gl_InstanceIndex', 'gl_InstanceID')
    assert text.count('#version 450') == 1
    # mix() of whole numbers is GLSL 4.5's; Mesa has it as this extension
    return '#version 430 core\n#extension GL_EXT_shader_integer_mix : require\n' + define + text[text.index('#version 450') + 12:]

# the Switch's old driver: a vector's part chosen at run time is taken by comparing
INDEXED = 'u.f[4][int((n >> 19) & 3u)]'
CHOSEN = '(((n >> 19) & 3u) == 0u ? u.f[4].x : ((n >> 19) & 3u) == 1u ? u.f[4].y : ((n >> 19) & 3u) == 2u ? u.f[4].z : u.f[4].w)'

# The screens are drawn at a whole number of times the game's own size (rr_gl.c, SCALE), so a pixel of theirs lies in one
# texel of a layer's, a sprite's or an image's: that one is read, and not the 2 x 2 around the nearest edge
WHOLE = ('tiles.frag', 'tiles_solid.frag', 'image.frag', 'sprites.frag', 'sprites_solid.frag', 'sprites_p2.frag', 'sprites_solid_p2.frag')
def one_texel(name, text):
    if name not in WHOLE:
        return text
    for a, b in (('j < 2; j++', 'j < 1; j++'), ('i < 2; i++', 'i < 1; i++'), ('    sharp(v_t, k, w);', '    k = ivec2(floor(v_t)) + 1, w = vec2(0.0);')):
        assert text.count(a) == 1, (name, a, text.count(a))
        text = text.replace(a, b)
    # a sample a pixel: what is not left out covers it, and a mask written keeps the GPU from leaving out what is hidden
    return re.sub(r'gl_SampleMask\[0\] = [^;]*;', '', text)

# The frame's words are read as a texture (binding 13): the Switch's driver reads a storage buffer past the GPU's caches
STORE = 'layout(std430, binding = 1) readonly buffer W { uint w[]; } data;'
def words(text):
    for a, b in ((STORE, 'layout(binding = 13) uniform usamplerBuffer words_;'),
                 ('uint word(int k) { return data.w[k]; }', 'uint word(int k) { return texelFetch(words_, k).r; }'),
                 ('uintBitsToFloat(data.w[k])', 'uintBitsToFloat(texelFetch(words_, k).r)')):
        assert text.count(a) == 1, (a, text.count(a))
        text = text.replace(a, b)
    text = text.replace('MATHS_DATA.w[MATHS_DATA.w[MATHS_U.i[7].w - 1] + uint(y * per + (x >> 5))]',
                        'texelFetch(words_, int(texelFetch(words_, MATHS_U.i[7].w - 1).r) + y * per + (x >> 5)).r')
    for k in ('MATHS_U.i[7].w - 2', 'at + clamp(int(r), 0, last)', 'at + clamp(int(r) + 1, 0, last)'):     # a fixed colour that fades
        text = text.replace('MATHS_DATA.w[%s]' % k, 'texelFetch(words_, %s).r' % k)
    code = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    assert 'data.w[' not in code and 'MATHS_DATA.w[' not in code
    return text

# Mode 7's plane: the engine keeps the whole of it as pictures in colour, one for each palette that a line of the screen has, and
# makes them again as the colours move: 2 pictures a second on the Switch (the land in the story's opening). Here a pixel looks its
# texels up in the map (ti2: rr_gl.c, lay_ground), the tiles and the palette: up to eight across its footprint where the plane is
# drawn smaller than its texels, else the one at its centre, as the console does. What is the same for all of them is worked
# out once, and hardly anything in the loop is a branch: it took 20 ms a picture on the Switch before
def plane(text):
    head, main = text[:text.index('void add_texel(')], text[text.index('void main()'):]
    a, b = main.index('    if (u.i[7].x != 0 && max(lx, ly) > 1.0)'), main.index('    int m = cover_mask(acc.a);')
    main = main[:a] + '''    ivec2 map = textureSize(ti2, 0), atlas = textureSize(ti1, 0);
    int side = textureSize(ti0, 0).x, tpp = u.i[6].z, outside = u.i[6].y, prow = u.i[2].w, cols = atlas.x / (8 * tpp);
    /* a texel's colour, and what the rest of it is where it shows (i[6].x: 1 BG1, 2 and 3 BG2's priorities) */
    uint colour = u.i[6].x == 1 ? 0xFFu : 0x7Fu, rest = u.i[6].x == 3 ? 0x80u : 0u;
    bool straight = u.i[6].x == 1 && u.i[3].z != 0;     /* the world's maps */
    float col = 1.0 / float(cols);
    int across = lx > 1.0 ? 2 : 1, down = ly > 2.0 ? 4 : ly > 1.0 ? 2 : 1, n = across * down;
    dx /= float(across);
    dy /= float(down);
    t -= dx * (float(across - 1) * 0.5) + dy * (float(down - 1) * 0.5);
    for (int k = 0; k < n; k++) {
        ivec2 at = ivec2(floor(t + dx * float(k & (across - 1)) + dy * float(k >> (across - 1)))), p = at & (side - 1), m = p >> 3;
        bool past = at != p, own = !(past && outside == 2) && m.x < map.x && m.y < map.y;
        int tile = int(texelFetch(ti2, m, 0).r & (own ? 0xFFu : 0u)), row = int((float(tile) + 0.5) * col);
        p = (ivec2(tile - row * cols, row) * 8 + (p & 7)) * tpp + (tpp >> 1);
        uint c = texelFetch(ti1, p, 0).r;
        bool shown = (c & colour) != 0u && (c & ~colour) == rest && !(past && outside == 1) && p.y < atlas.y;
        vec4 seen = vec4(0.0, 0.0, 0.0, 1.0);
        if (straight)
            seen.rgb = direct(c, 0u);
        else
            seen.rgb = texelFetch(tc0, ivec2(int(c & colour), prow), 0).rgb;
        acc += seen * (shown ? 1.0 : 0.0);
    }
    acc /= float(n);
''' + main[b:]
    return head + main.replace('gl_SampleMask[0] = m;', '')

def own(src, text):
    if src.endswith('/mode7.frag'):
        text = plane(text)
    return words(text) if STORE in text else text

# The same program for many draws at a time (rr_gl.c, "many draws as one"): each instance looks up, in the frame's words from
# map_ on, which draw's block it goes by and which of that draw's instances it is
BLOCK = 'layout(std140, binding = 0) uniform D { vec4 f[8]; ivec4 i[8]; } u;'
MANY = 'struct Draw_ { vec4 f[8]; ivec4 i[8]; };\nlayout(std140, binding = 0) uniform D { Draw_ b[64]; } all_;\n'
MANY_ONES = (0, 1, 3, 13)      # fill, tiles, mode7, tiles_solid
def many(text, stage):
    assert text.count(BLOCK) == 1 and text.count('void main()\n{\n') == 1
    if stage == 'frag':
        return text.replace(BLOCK, MANY + 'layout(location = 8) flat in int block_;\n#define u all_.b[block_]')
    text = text.replace(BLOCK, MANY + 'layout(location = 0) uniform int map_;\nlayout(location = 8) flat out int block_;\nint draw_, inst_;\n#define u all_.b[draw_]')
    text = text.replace('(gl_VertexID / 6)', 'inst_')
    return text.replace('void main()\n{\n', 'void main()\n{\n    uint place_ = word(map_ + gl_VertexID / 6);\n    draw_ = int(place_ >> 24u);\n'
                        '    inst_ = int(place_ & 0xFFFFFFu);\n    block_ = draw_;\n')

# FLAT: an instance's six vertices as plain ones, numbered on (rr_gl.c, draw); not list_mesh, whose instances are whole meshes
def flat(name, text):
    if name == 'mode7.vert':        # one rectangle, in a draw of many the next six are another's
        return text.replace('corner(gl_VertexID)', 'corner(gl_VertexID % 6)')
    if name == 'list_mesh.vert' or 'gl_InstanceID' not in text:
        return text
    assert text.count('gl_VertexID') == 1, name
    return text.replace('gl_VertexID', 'gl_VertexID % 6').replace('gl_InstanceID', '(gl_VertexID / 6)')

# class 3: the solid tiles and the mixed ones in one draw (rr_gl.c, thin_pair)
def both(name, text):
    if name != 'tiles.vert':
        return text
    a = 'if (int(cl) != u.i[6].x) {'
    assert text.count(a) == 1
    return text.replace(a, 'if (u.i[6].x == 3 ? cl == 0u : int(cl) != u.i[6].x) {')

# The text layer (two bits a texel) writes into the window's alpha, which nothing else reads, what a dot of it is: 0 one of a mesh
# (rr_gl.c, mesh_mark: 0xF0 and its colour), 0.5 another. rr_gl.c's "even" makes the mesh one see-through colour after that
def meshed(name, text):
    if name == 'image_dots.frag':       # a small screen shown in the window's: with its marks
        for a, b in (('o = vec4(texelFetch(tc0, clamp(k - 1 + ivec2(w), ivec2(0), last), 0).rgb, 1.0);', 'o = texelFetch(tc0, clamp(k - 1 + ivec2(w), ivec2(0), last), 0);'),
                     ('vec3 acc = vec3(0.0);', 'vec4 acc = vec4(0.0);'), ('last), 0).rgb * share(w, i, j);', 'last), 0) * share(w, i, j);'), ('o = vec4(acc, 1.0);', 'o = acc;')):
            assert text.count(a) == 1, a
            text = text.replace(a, b)
        return text
    if name not in ('tiles.frag', 'tiles_solid.frag', 'layer.frag'):
        return text
    a, b = 'pal * 4u + c, prow)', re.compile(r'(    o = nshvc_maths\(colour\((c|texelFetch\(ti0, v_o \+ q, 0\)\.r), [^;]*;)')
    assert text.count(a) == 1 and len(b.findall(text)) == 1, name
    return b.sub(lambda m: m.group(1) + '\n    if (u.i[3].x == 2 && (int(u.f[1].z) & 1) != 0)\n        o.a = %s;' %
                 ('c > 3u ? 0.0 : 0.5' if m.group(2) == 'c' else '0.5'), text.replace(a, 'pal * 4u + (c & 3u), prow)'))

# The Switch compiles these texts at every start, and takes long over functions that a program never calls: without them, and
# without comments, a fifth is left
def trimmed(text):
    text = re.sub(r'//[^\n]*', '', re.sub(r'/\*.*?\*/', ' ', text, flags=re.S))
    text = '\n'.join(l.strip() for l in text.split('\n') if l.strip())
    at = 0
    while True:
        m = re.compile(r'^[a-z]\w* (\w+)\([^;{}()]*\)\s*\{', re.M).search(text, at)
        if not m:
            return text
        end, depth = m.end(), 1
        while depth:
            depth += {'{': 1, '}': -1}.get(text[end], 0)
            end += 1
        rest = text[:m.start()] + text[end:]
        if m.group(1) == 'main' or '#' in text[m.start():end] or re.search(r'\b%s\b' % m.group(1), rest):
            at = m.end()
        else:
            text, at = rest, 0          # those that it alone called may go too

def literal(name, text):
    text = trimmed(text)
    lines = ('    "%s\\n"' % l.replace('\\', '\\\\').replace('"', '\\"') for l in text.split('\n'))
    return 'static const char %s[] =\n%s;\n' % (name, '\n'.join(lines))

with open(out + 'rr_glsl.h.new', 'w') as f:
    f.write('/* rr_glsl.h: written by port/build-shaders.sh: do not edit. */\n')
    for n, path in enumerate(listed):
        for stage, short in (('vert', 'vs'), ('frag', 'fs')):
            src = path + '.' + stage
            if not os.path.exists(src):         # it shares its parent's, named before the first underscore
                src = os.path.join(os.path.dirname(path), os.path.basename(path).split('_')[0] + '.' + stage)
            f.write('/* %d: %s */\n' % (n, os.path.basename(src)))
            text = (one_texel(os.path.basename(src), own(src, desktop(open(src).read(), '#define FRAG 1\n' if stage == 'frag' else '').replace(INDEXED, CHOSEN))))
            text = meshed(os.path.basename(src), both(os.path.basename(src), flat(os.path.basename(src), text)))
            f.write(literal('k_%d_%s' % (n, short), text))
            if n in MANY_ONES:
                f.write(literal('k_%d_%s_many' % (n, short), many(text, stage)))
    for stage, short in (('vert', 'vs'), ('frag', 'fs')):       # port/layer.*: in the place of tiles.*, for many draws only
        src = root + '/port/layer.' + stage
        text = meshed('layer.' + stage, flat('layer.' + stage, own(src, desktop(open(src).read(), '#define FRAG 1\n' if stage == 'frag' else ''))))
        f.write(literal('k_layer_%s_many' % short, many(text, stage)))
    f.write('#define RR_MANY_TABLE %s\n' % ', '.join('[%d] = { k_%d_vs_many, k_%d_fs_many }' % (n, n, n) for n in MANY_ONES))
    f.write('#define RR_PROGRAM_TABLE %s\n' % ', '.join('{ k_%d_vs, k_%d_fs }' % (n, n) for n in range(len(listed))))

new, old = out + 'rr_glsl.h.new', out + 'rr_glsl.h'     # what stays the same is not built again
if os.path.exists(old) and open(old).read() == open(new).read():
    os.remove(new)
else:
    os.replace(new, old)
print('shaders: %d programs' % len(listed))
PY
