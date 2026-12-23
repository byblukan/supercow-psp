#include "sc_character.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SC_CHAR_MAX_VERTICES 8192
#define SC_CHAR_MAX_BONES    128
#define SC_CHAR_MAX_FACES    16384

typedef struct {
    float weight;
    int32_t bone;
    float offset[3];
} SCLink;

typedef struct {
    int32_t child_count;
    int32_t children[5];
} SCBone;

typedef struct {
    const unsigned char *data;
    size_t size;
    size_t pos;
} SCReader;

typedef struct {
    int numbones;
    int frame_time_ms;
    int frame_count;
    float *movement;
    float *quaternions; /* [bone][frame][x,y,z,w] */
} SCAnimation;

typedef struct {
    int num_vertices, num_bones, num_faces;
    SCBone *bones;
    float *bone_offsets;
    SCLink *links;
    int32_t *faces;
    float *uvs;
    float *skinned;
    SCCharVertex *sorted_corners;
    float *face_depths;
    int *face_order;
    float *local_matrices, *world_matrices, *bone_positions;
    unsigned char *visited;
    float *previous; /* local quaternions and root, private hero only */
    float remaining_ms;
    SCAnimation animations[SC_ANIM_COUNT];
} SCCharacterData;

static char char_error[192];

const char *sc_character_error(void)
{
    return char_error;
}

static int read_bytes(SCReader *r, void *out, size_t count)
{
    if (!r || r->pos > r->size || count > r->size - r->pos) return -1;
    memcpy(out, r->data + r->pos, count);
    r->pos += count;
    return 0;
}

static int read_i32(SCReader *r, int32_t *out)
{
    unsigned char b[4];
    if (read_bytes(r, b, sizeof(b)) != 0) return -1;
    *out = (int32_t)((uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                     ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24));
    return 0;
}

static int read_f32(SCReader *r, float *out)
{
    int32_t signed_bits;
    uint32_t bits;
    if (read_i32(r, &signed_bits) != 0) return -1;
    bits = (uint32_t)signed_bits;
    memcpy(out, &bits, sizeof(bits));
    return isfinite(*out) ? 0 : -1;
}

static void set_error(const char *message)
{
    snprintf(char_error, sizeof(char_error), "%s", message);
}

static void free_animation(SCAnimation *animation)
{
    if (!animation) return;
    free(animation->movement);
    free(animation->quaternions);
    memset(animation, 0, sizeof(*animation));
}

void sc_character_free(SCCharacter *character)
{
    SCCharacterData *data;
    if (!character) return;
    data = (SCCharacterData *)character->runtime_data;
    if (data) {
        free(data->bones); free(data->bone_offsets); free(data->links);
        free(data->faces); free(data->uvs); free(data->skinned);
        free(data->sorted_corners); free(data->face_depths); free(data->face_order);
        free(data->local_matrices); free(data->world_matrices); free(data->bone_positions);
        free(data->visited);
        free(data->previous);
        for (int i = 0; i < SC_ANIM_COUNT; i++) free_animation(&data->animations[i]);
        free(data);
    }
    free(character->corners);
    memset(character, 0, sizeof(*character));
}

static int calculate_bone_position(int bone, int count, const SCBone *bones,
                                   const float *bone_offsets, float *positions,
                                   unsigned char *visited)
{
    int j;
    if (bone < 0 || bone >= count) return -1;
    if (visited[bone]) return 0;
    visited[bone] = 1;
    for (j = 0; j < bones[bone].child_count; j++) {
        int child = bones[bone].children[j];
        int k;
        if (child < 0 || child >= count || visited[child]) return -1;
        for (k = 0; k < 3; k++)
            positions[child * 3 + k] = positions[bone * 3 + k] + bone_offsets[child * 3 + k];
        if (calculate_bone_position(child, count, bones, bone_offsets, positions, visited) != 0)
            return -1;
    }
    return 0;
}

/* Stable counting sort of face indices by quantized depth: O(n + 256)
   instead of the O(n^2) insertion sort (~286k comparisons per frame for
   the cow's 756 faces). Faces inside one depth bucket keep mesh order;
   the renderer also depth-tests, so intra-bucket order is not visible. */
static void counting_sort_faces(const float *depths, int *order, int count)
{
    float mn, mx;
    int counts[256];
    int i, b, sum;
    if (count <= 0 || !depths || !order) return;
    mn = mx = depths[0];
    for (i = 1; i < count; i++) {
        if (depths[i] < mn) mn = depths[i];
        if (depths[i] > mx) mx = depths[i];
    }
    memset(counts, 0, sizeof(counts));
    for (i = 0; i < count; i++) {
        float t = (mx > mn) ? (depths[i] - mn) / (mx - mn) : 0.0f;
        b = (int)(t * 255.0f);
        if (b < 0) b = 0;
        if (b > 255) b = 255;
        counts[b]++;
    }
    sum = 0;
    for (b = 0; b < 256; b++) { int c = counts[b]; counts[b] = sum; sum += c; }
    for (i = 0; i < count; i++) {
        float t = (mx > mn) ? (depths[i] - mn) / (mx - mn) : 0.0f;
        b = (int)(t * 255.0f);
        if (b < 0) b = 0;
        if (b > 255) b = 255;
        order[counts[b]++] = i;
    }
}

int sc_character_load_skeleton(SCCharacter *character, const char *path)
{
    FILE *f = NULL;
    unsigned char *blob = NULL;
    float *bone_offsets = NULL, *bone_positions = NULL, *skinned = NULL;
    float *uvs = NULL;
    SCLink *links = NULL;
    SCBone *bones = NULL;
    int32_t *faces = NULL;
    unsigned char *visited = NULL;
    SCCharVertex *sorted_corners = NULL;
    float *face_depths = NULL;
    int *face_order = NULL;
    int32_t num_vertices, num_bones, num_faces;
    size_t blob_size;
    SCReader r;
    SCCharacterData *runtime = NULL;
    int i, j, rc = -1;

    if (!character || !path) { set_error("bad argument"); return -1; }
    /* Free any previous skeleton/corners instead of leaking them
       (level reloads load the cow again; ~130 KB lost per entry). */
    sc_character_free(character);
    char_error[0] = '\0';
    f = fopen(path, "rb");
    if (!f) { set_error("cannot open skeleton"); goto done; }
    if (fseek(f, 0, SEEK_END) != 0 || (long)(blob_size = (size_t)ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET) != 0) {
        set_error("cannot seek skeleton"); goto done;
    }
    if (blob_size < 8 || blob_size > 4u * 1024u * 1024u) {
        set_error("invalid skeleton size"); goto done;
    }
    blob = (unsigned char *)malloc(blob_size);
    if (!blob) { set_error("out of memory reading skeleton"); goto done; }
    if (fread(blob, 1, blob_size, f) != blob_size) {
        set_error("short skeleton read"); goto done;
    }
    fclose(f); f = NULL;
    r.data = blob; r.size = blob_size; r.pos = 0;

    if (read_i32(&r, &num_vertices) || read_i32(&r, &num_bones) ||
        num_vertices <= 0 || num_vertices > SC_CHAR_MAX_VERTICES ||
        num_bones <= 0 || num_bones > SC_CHAR_MAX_BONES) {
        set_error("invalid skeleton vertex/bone counts"); goto done;
    }
    bone_offsets = (float *)calloc((size_t)num_bones * 3, sizeof(float));
    bone_positions = (float *)calloc((size_t)num_bones * 3, sizeof(float));
    visited = (unsigned char *)calloc((size_t)num_bones, 1);
    links = (SCLink *)calloc((size_t)num_vertices * 3, sizeof(SCLink));
    bones = (SCBone *)calloc((size_t)num_bones, sizeof(SCBone));
    skinned = (float *)calloc((size_t)num_vertices * 3, sizeof(float));
    if (!bone_offsets || !bone_positions || !visited || !links || !bones || !skinned) {
        set_error("out of memory parsing skeleton"); goto done;
    }

    for (i = 0; i < num_bones * 3; i++)
        if (read_f32(&r, &bone_offsets[i]) != 0) { set_error("bad bone offset"); goto done; }
    for (i = 0; i < num_vertices; i++) {
        for (j = 0; j < 3; j++) {
            SCLink *link = &links[i * 3 + j];
            if (read_f32(&r, &link->weight) != 0 || read_i32(&r, &link->bone) != 0 ||
                read_f32(&r, &link->offset[0]) != 0 ||
                read_f32(&r, &link->offset[1]) != 0 ||
                read_f32(&r, &link->offset[2]) != 0) {
                set_error("truncated skin links"); goto done;
            }
            if (link->weight < -0.001f || link->weight > 1.001f ||
                (link->weight > 0.00001f && (link->bone < 0 || link->bone >= num_bones))) {
                set_error("invalid skin link"); goto done;
            }
        }
    }
    for (i = 0; i < num_bones; i++) {
        unsigned char name[32];
        if (read_i32(&r, &bones[i].child_count) != 0 ||
            bones[i].child_count < 0 || bones[i].child_count > 5) {
            set_error("invalid bone hierarchy"); goto done;
        }
        for (j = 0; j < 5; j++)
            if (read_i32(&r, &bones[i].children[j]) != 0) { set_error("truncated bone children"); goto done; }
        if (read_bytes(&r, name, sizeof(name)) != 0) { set_error("truncated bone name"); goto done; }
    }
    if (read_i32(&r, &num_faces) != 0 || num_faces <= 0 || num_faces > SC_CHAR_MAX_FACES) {
        set_error("invalid face count"); goto done;
    }
    faces = (int32_t *)malloc((size_t)num_faces * 3 * sizeof(int32_t));
    uvs = (float *)malloc((size_t)num_faces * 3 * 2 * sizeof(float));
    character->corners = (SCCharVertex *)malloc((size_t)num_faces * 3 * sizeof(SCCharVertex));
    if (!faces || !uvs || !character->corners) { set_error("out of memory building mesh"); goto done; }
    for (i = 0; i < num_faces * 3; i++) {
        if (read_i32(&r, &faces[i]) != 0 || faces[i] < 0 || faces[i] >= num_vertices) {
            set_error("invalid face index"); goto done;
        }
    }
    for (i = 0; i < num_faces * 3 * 2; i++) {
        if (read_f32(&r, &uvs[i]) != 0 || uvs[i] < -0.01f || uvs[i] > 1.01f) {
            set_error("invalid texture coordinate"); goto done;
        }
    }
    if (r.pos != r.size) { set_error("unexpected trailing skeleton data"); goto done; }

    if (calculate_bone_position(0, num_bones, bones, bone_offsets, bone_positions, visited) != 0) {
        set_error("invalid/cyclic bone hierarchy"); goto done;
    }
    for (i = 0; i < num_vertices; i++) {
        for (j = 0; j < 3; j++) {
            const SCLink *link = &links[i * 3 + j];
            int k;
            if (link->weight <= 0.00001f) continue;
            for (k = 0; k < 3; k++)
                skinned[i * 3 + k] += link->weight *
                    (link->offset[k] + bone_positions[link->bone * 3 + k]);
        }
    }

    character->min_x = character->max_x = skinned[0];
    character->min_y = character->max_y = skinned[1];
    for (i = 1; i < num_vertices; i++) {
        if (skinned[i * 3] < character->min_x) character->min_x = skinned[i * 3];
        if (skinned[i * 3] > character->max_x) character->max_x = skinned[i * 3];
        if (skinned[i * 3 + 1] < character->min_y) character->min_y = skinned[i * 3 + 1];
        if (skinned[i * 3 + 1] > character->max_y) character->max_y = skinned[i * 3 + 1];
    }
    if (!(character->max_x > character->min_x) || !(character->max_y > character->min_y)) {
        set_error("degenerate character bounds"); goto done;
    }

    character->num_vertices = num_vertices;
    character->num_bones = num_bones;
    character->num_faces = num_faces;
    for (i = 0; i < num_faces * 3; i++) {
        SCCharVertex *v = &character->corners[i];
        int source = faces[i];
        v->x = skinned[source * 3] - (character->min_x + character->max_x) * 0.5f;
        v->y = skinned[source * 3 + 1] - character->min_y;
        v->z = skinned[source * 3 + 2];
        v->u = uvs[i * 2];
        v->v = 1.0f - uvs[i * 2 + 1];
    }

    /* Flatten the side-view model; painter-sort by depth so near surfaces cover far ones. */
    sorted_corners = (SCCharVertex *)malloc((size_t)num_faces * 3 * sizeof(SCCharVertex));
    face_depths = (float *)malloc((size_t)num_faces * sizeof(float));
    face_order = (int *)malloc((size_t)num_faces * sizeof(int));
    if (!sorted_corners || !face_depths || !face_order) {
        set_error("out of memory sorting character mesh"); goto done;
    }
    for (i = 0; i < num_faces; i++) {
        face_depths[i] = (character->corners[i*3].z + character->corners[i*3+1].z +
                          character->corners[i*3+2].z) / 3.0f;
        face_order[i] = i;
    }
    counting_sort_faces(face_depths, face_order, num_faces);
    for (i = 0; i < num_faces; i++)
        memcpy(&sorted_corners[i*3], &character->corners[face_order[i]*3],
               3 * sizeof(SCCharVertex));
    memcpy(character->corners, sorted_corners,
           (size_t)num_faces * 3 * sizeof(SCCharVertex));
    runtime = (SCCharacterData *)calloc(1, sizeof(*runtime));
    if (!runtime) { set_error("out of memory retaining character data"); goto done; }
    runtime->num_vertices = num_vertices;
    runtime->num_bones = num_bones;
    runtime->num_faces = num_faces;
    runtime->bones = bones; bones = NULL;
    runtime->bone_offsets = bone_offsets; bone_offsets = NULL;
    runtime->links = links; links = NULL;
    runtime->faces = faces; faces = NULL;
    runtime->uvs = uvs; uvs = NULL;
    runtime->skinned = skinned; skinned = NULL;
    runtime->sorted_corners = sorted_corners; sorted_corners = NULL;
    runtime->face_depths = face_depths; face_depths = NULL;
    runtime->face_order = face_order; face_order = NULL;
    runtime->local_matrices = (float *)malloc((size_t)num_bones * 9 * sizeof(float));
    runtime->world_matrices = (float *)calloc((size_t)num_bones * 9, sizeof(float));
    runtime->bone_positions = (float *)calloc((size_t)num_bones * 3, sizeof(float));
    runtime->visited = (unsigned char *)calloc((size_t)num_bones, 1);
    if (!runtime->local_matrices || !runtime->world_matrices ||
        !runtime->bone_positions || !runtime->visited) {
        character->runtime_data = runtime; runtime = NULL;
        set_error("out of memory preparing animation buffers"); goto done;
    }
    character->runtime_data = runtime; runtime = NULL;
    rc = 0;

done:
    if (f) fclose(f);
    free(blob); free(bone_offsets); free(bone_positions); free(visited);
    free(links); free(bones); free(skinned); free(faces); free(uvs);
    free(sorted_corners); free(face_depths); free(face_order); free(runtime);
    if (rc != 0) sc_character_free(character);
    return rc;
}

static void quaternion_multiply(const float a[4], const float b[4], float out[4])
{
    out[0] = a[3]*b[0] + a[0]*b[3] + a[1]*b[2] - a[2]*b[1];
    out[1] = a[3]*b[1] - a[0]*b[2] + a[1]*b[3] + a[2]*b[0];
    out[2] = a[3]*b[2] + a[0]*b[1] - a[1]*b[0] + a[2]*b[3];
    out[3] = a[3]*b[3] - a[0]*b[0] - a[1]*b[1] - a[2]*b[2];
}

static void euler_to_quaternion(float x, float y, float z, float out[4])
{
    float qx[4] = {sinf(x*0.5f),0,0,cosf(x*0.5f)};
    float qy[4] = {0,sinf(y*0.5f),0,cosf(y*0.5f)};
    float qz[4] = {0,0,sinf(z*0.5f),cosf(z*0.5f)};
    float tmp[4];
    quaternion_multiply(qy, qx, tmp);
    quaternion_multiply(qz, tmp, out);
}

static void quaternion_slerp(const float a[4], const float b_in[4], float t, float out[4])
{
    float b[4], dot = 0.0f, wa, wb;
    int i;
    for (i = 0; i < 4; i++) { b[i] = b_in[i]; dot += a[i] * b[i]; }
    if (dot < 0.0f) {
        dot = -dot;
        for (i = 0; i < 4; i++) b[i] = -b[i];
    }
    if (dot > 0.9995f) {
        float length = 0.0f;
        for (i = 0; i < 4; i++) { out[i] = a[i] + t * (b[i] - a[i]); length += out[i]*out[i]; }
        length = sqrtf(length);
        if (length > 0.0f) for (i = 0; i < 4; i++) out[i] /= length;
        return;
    }
    {
        float angle = acosf(dot);
        float sine = sinf(angle);
        wa = sinf((1.0f - t) * angle) / sine;
        wb = sinf(t * angle) / sine;
    }
    for (i = 0; i < 4; i++) out[i] = wa * a[i] + wb * b[i];
}

static void quaternion_to_matrix(const float q[4], float m[9])
{
    float x=q[0], y=q[1], z=q[2], w=q[3];
    m[0] = 1.0f - 2.0f*(y*y + z*z);
    m[1] = 2.0f*(x*y + z*w);
    m[2] = 2.0f*(x*z - y*w);
    m[3] = 2.0f*(x*y - z*w);
    m[4] = 1.0f - 2.0f*(x*x + z*z);
    m[5] = 2.0f*(y*z + x*w);
    m[6] = 2.0f*(x*z + y*w);
    m[7] = 2.0f*(y*z - x*w);
    m[8] = 1.0f - 2.0f*(x*x + y*y);
}

static void matrix_multiply(const float a[9], const float b[9], float out[9])
{
    int row, col, k;
    for (col = 0; col < 3; col++)
        for (row = 0; row < 3; row++) {
            float value = 0.0f;
            for (k = 0; k < 3; k++) value += a[k*3 + row] * b[col*3 + k];
            out[col*3 + row] = value;
        }
}

static void vector_matrix(const float v[3], const float m[9], float out[3])
{
    out[0] = m[0]*v[0] + m[3]*v[1] + m[6]*v[2];
    out[1] = m[1]*v[0] + m[4]*v[1] + m[7]*v[2];
    out[2] = m[2]*v[0] + m[5]*v[1] + m[8]*v[2];
}

int sc_character_load_animation(SCCharacter *character, const char *path, SCAnimationSlot slot)
{
    SCCharacterData *data = character ? (SCCharacterData *)character->runtime_data : NULL;
    SCAnimation parsed;
    FILE *f = NULL;
    unsigned char *blob = NULL;
    size_t size;
    SCReader r;
    int32_t bones, frame_ms, frames;
    int b, frame, i, rc = -1;
    memset(&parsed, 0, sizeof(parsed));
    char_error[0] = '\0';
    if (!data || !path) { set_error("animation without skeleton"); return -1; }
    if ((unsigned int)slot >= SC_ANIM_COUNT) { set_error("invalid animation slot"); return -1; }
    f = fopen(path, "rb");
    if (!f) { set_error("cannot open animation"); return -1; }
    if (fseek(f,0,SEEK_END) != 0) { set_error("cannot seek animation"); goto done; }
    {
        long length = ftell(f);
        if (length < 12 || length > 2*1024*1024) { set_error("invalid animation size"); goto done; }
        size = (size_t)length;
    }
    if (fseek(f,0,SEEK_SET) != 0) { set_error("cannot rewind animation"); goto done; }
    blob = (unsigned char *)malloc(size);
    if (!blob) { set_error("out of memory reading animation"); goto done; }
    if (fread(blob,1,size,f) != size) { set_error("short animation read"); goto done; }
    fclose(f); f=NULL;
    r.data=blob; r.size=size; r.pos=0;
    if (read_i32(&r,&bones) || read_i32(&r,&frame_ms) || read_i32(&r,&frames) ||
        bones != data->num_bones || frame_ms <= 0 || frames <= 0 || frames > 256) {
        set_error("invalid animation header"); goto done;
    }
    parsed.movement=malloc(frames*3*sizeof(float));
    if (!parsed.movement) { set_error("out of memory for movement"); goto done; }
    for (i=0;i<frames*3;i++) {
        if (read_f32(&r,&parsed.movement[i]) || !isfinite(parsed.movement[i])) { set_error("truncated animation movement"); goto done; }
    }
    parsed.quaternions=(float *)malloc((size_t)bones*frames*4*sizeof(float));
    if (!parsed.quaternions) { set_error("out of memory for animation"); goto done; }
    for (b=0;b<bones;b++) for (frame=0;frame<frames;frame++) {
        float euler[3], q[4];
        for (i=0;i<3;i++) if (read_f32(&r,&euler[i])) { set_error("truncated animation bones"); goto done; }
        euler_to_quaternion(euler[0],euler[1],euler[2],q);
        memcpy(&parsed.quaternions[((size_t)b*frames+frame)*4],q,sizeof(q));
    }
    if (r.pos != r.size) { set_error("unexpected animation data"); goto done; }
    parsed.numbones=bones; parsed.frame_time_ms=frame_ms; parsed.frame_count=frames;
    free_animation(&data->animations[slot]);
    data->animations[slot] = parsed;
    memset(&parsed,0,sizeof(parsed));
    rc=0;
done:
    if (f) fclose(f);
    free(blob); free_animation(&parsed);
    return rc;
}

static int prepare_bone(SCCharacterData *data, int bone, const float *local_matrices,
                        float *world_matrices, float *world_positions,
                        unsigned char *visited)
{
    int j, k;
    if (bone < 0 || bone >= data->num_bones || visited[bone]) return -1;
    visited[bone]=1;
    for (j=0;j<data->bones[bone].child_count;j++) {
        int child=data->bones[bone].children[j];
        float *parent_matrix=&world_matrices[bone*9];
        float *child_matrix;
        float offset[3], rotated[3];
        if (child < 0 || child >= data->num_bones || visited[child]) return -1;
        child_matrix=&world_matrices[child*9];
        matrix_multiply(parent_matrix,&local_matrices[child*9],child_matrix);
        for (k=0;k<3;k++) offset[k]=data->bone_offsets[child*3+k];
        vector_matrix(offset,parent_matrix,rotated);
        for (k=0;k<3;k++) world_positions[child*3+k]=world_positions[bone*3+k]+rotated[k];
        if (prepare_bone(data,child,local_matrices,world_matrices,world_positions,visited)!=0)
            return -1;
    }
    return 0;
}

static void pose_character(SCCharacter *character, SCAnimationSlot slot, float dt, int absolute, int painter_sort)
{
    SCCharacterData *data=character ? (SCCharacterData *)character->runtime_data : NULL;
    SCAnimation *anim;
    float *local, *world, *bone_pos, *skinned;
    unsigned char *visited;
    int b, i, j, frame0, frame1;
    float fraction, pose_min_x, pose_max_x, pose_min_y;
    if (!data || (unsigned int)slot >= SC_ANIM_COUNT) return;
    anim = &data->animations[slot];
    if (anim->frame_count <= 0) {
        slot = SC_ANIM_STAND;
        anim = &data->animations[slot];
    }
    if (anim->frame_count<=0 || anim->numbones!=data->num_bones) return;
    float blend = 1, root[3];
    int hero = !absolute && !painter_sort;
    if (!hero) data->remaining_ms = 0;
    if (character->animation_state != (int)slot) {
        if (hero && data->previous && character->animation_state != SC_ANIM_DEATH)
            data->remaining_ms = slot == SC_ANIM_SHOCK ? 50 :
                                 slot == SC_ANIM_LOOKDOWN ? 500 : 200;
        character->animation_state = slot;
        character->animation_time_ms=0.0f;
    }
    if (absolute) {
        if (slot == SC_ANIM_JUMP || slot == SC_ANIM_FALL)
            character->animation_time_ms = fminf(1, fmaxf(0, dt)) *
                (anim->frame_count - 1) * anim->frame_time_ms;
        else
            character->animation_time_ms = fmodf(fmaxf(0, dt) * 1000.0f,
                                                (float)anim->frame_count * anim->frame_time_ms);
    } else {
        if (dt<0.0f) dt=0.0f;
        if (dt>0.1f) dt=0.1f;
        float elapsed = dt*1000;
        /* Blend the displayed pose toward frame zero. Using the remaining
           interval keeps the blend linear even if a transition is interrupted. */
        if (data->remaining_ms > 0) {
            blend = fminf(1, elapsed / data->remaining_ms);
            float used = fminf(elapsed, data->remaining_ms);
            elapsed -= used;
            data->remaining_ms -= used;
        }
        character->animation_time_ms += elapsed;
    }
    {
        float duration=(float)anim->frame_count*(float)anim->frame_time_ms;
        if (slot == SC_ANIM_JUMP || slot == SC_ANIM_FALL || slot == SC_ANIM_DEATH || slot == SC_ANIM_SHOCK) {
            float last_frame = duration - anim->frame_time_ms;
            if (character->animation_time_ms > last_frame)
                character->animation_time_ms = last_frame;
        } else {
            while (character->animation_time_ms>=duration) character->animation_time_ms-=duration;
        }
        frame0=(int)(character->animation_time_ms/(float)anim->frame_time_ms);
        fraction=(character->animation_time_ms/(float)anim->frame_time_ms)-(float)frame0;
        frame1=(frame0+1)%anim->frame_count;
    }
    local=data->local_matrices; world=data->world_matrices;
    if (hero && !data->previous)
        data->previous = malloc((data->num_bones*4+3)*sizeof(float));
    float *history = hero ? data->previous : NULL;
    for (i=0;i<3;i++) {
        float a = anim->movement[frame0*3+i];
        root[i] = a + fraction*(anim->movement[frame1*3+i]-a);
        if (history) {
            float *prev = history + data->num_bones*4+i;
            if (blend < 1) root[i] = *prev + blend*(root[i]-*prev);
            *prev = root[i];
        }
    }
    bone_pos=data->bone_positions; visited=data->visited; skinned=data->skinned;
    memset(world,0,(size_t)data->num_bones*9*sizeof(float));
    memset(bone_pos,0,(size_t)data->num_bones*3*sizeof(float));
    memset(visited,0,(size_t)data->num_bones);
    for (b=0;b<data->num_bones;b++) {
        float q[4];
        const float *q0=&anim->quaternions[((size_t)b*anim->frame_count+frame0)*4];
        const float *q1=&anim->quaternions[((size_t)b*anim->frame_count+frame1)*4];
        quaternion_slerp(q0,q1,fraction,q);
        if (history) {
            float *prev = history + b*4;
            if (blend < 1) quaternion_slerp(prev,q,blend,q);
            memcpy(prev,q,sizeof(q));
        }
        quaternion_to_matrix(q,&local[b*9]);
    }
    memcpy(world, local, 9 * sizeof(float));
    if (prepare_bone(data,0,local,world,bone_pos,visited)!=0) return;
    /* Accumulate the up-to-3 bone links in registers and store each
       skinned vertex once (no memset + read-modify-write traffic). */
    for (i=0;i<data->num_vertices;i++) {
        const SCLink *link=&data->links[i*3];
        float acc0=0.0f, acc1=0.0f, acc2=0.0f;
        int k;
        for (j=0;j<3;j++,link++) {
            float w=link->weight;
            const float *m, *o, *bp;
            float t0, t1, t2;
            if (w<=0.00001f) continue;
            m=&world[link->bone*9];
            o=link->offset;
            bp=&bone_pos[link->bone*3];
            t0=m[0]*o[0]+m[3]*o[1]+m[6]*o[2]+bp[0];
            t1=m[1]*o[0]+m[4]*o[1]+m[7]*o[2]+bp[1];
            t2=m[2]*o[0]+m[5]*o[1]+m[8]*o[2]+bp[2];
            acc0+=w*t0;
            acc1+=w*t1;
            acc2+=w*t2;
        }
        k=i*3;
        skinned[k]=acc0;
        skinned[k+1]=acc1;
        skinned[k+2]=acc2;
    }
    /* Gameplay projects Y horizontally and Z vertically. Keep the authored
       root translation, independent of limb extremes and instance order. */
    if (!painter_sort) {
        character->pose_center_x = -root[0];
        character->pose_min_y = -root[1];
        character->pose_z = root[2];
    } else {
        character->pose_z = 0;
        pose_min_x=pose_max_x=skinned[0];
        pose_min_y=skinned[1];
        for (i=1;i<data->num_vertices;i++) {
            if (skinned[i*3]<pose_min_x) pose_min_x=skinned[i*3];
            if (skinned[i*3]>pose_max_x) pose_max_x=skinned[i*3];
            if (skinned[i*3+1]<pose_min_y) pose_min_y=skinned[i*3+1];
        }
        character->pose_center_x=(pose_min_x+pose_max_x)*0.5f;
        character->pose_min_y=pose_min_y;
    }
    for (i=0;i<data->num_faces*3;i++) {
        SCCharVertex *v=&character->corners[i];
        int source=data->faces[i];
        v->x=skinned[source*3]-character->pose_center_x;
        v->y=skinned[source*3+1]-character->pose_min_y;
        v->z=skinned[source*3+2]+character->pose_z;
        v->u=data->uvs[i*2];
        v->v=1.0f-data->uvs[i*2+1];
    }
    if (!painter_sort) return; /* GE depth testing resolves visibility. */
    for (i=0;i<data->num_faces;i++) {
        data->face_depths[i]=(character->corners[i*3].z+character->corners[i*3+1].z+character->corners[i*3+2].z)/3.0f;
        data->face_order[i]=i;
    }
    counting_sort_faces(data->face_depths, data->face_order, data->num_faces);
    for (i=0;i<data->num_faces;i++)
        memcpy(&data->sorted_corners[i*3],&character->corners[data->face_order[i]*3],3*sizeof(SCCharVertex));
    memcpy(character->corners,data->sorted_corners,(size_t)data->num_faces*3*sizeof(SCCharVertex));
}

int sc_character_bone_position(const SCCharacter *character, int bone, float out[3])
{
    SCCharacterData *data=character ? (SCCharacterData *)character->runtime_data : NULL;
    if (!data || !out || bone<0 || bone>=data->num_bones || !data->bone_positions) return -1;
    out[0]=data->bone_positions[bone*3]-character->pose_center_x;
    out[1]=data->bone_positions[bone*3+1]-character->pose_min_y;
    out[2]=data->bone_positions[bone*3+2]+character->pose_z;
    return 0;
}

void sc_character_update_animation(SCCharacter *character, SCAnimationSlot slot, float dt)
{
    pose_character(character, slot, dt, 0, 1);
}

void sc_character_sample_pose(SCCharacter *character, SCAnimationSlot slot, float time)
{
    pose_character(character, slot, time, 1, 0);
}


void sc_character_update_depth_pose(SCCharacter *character, SCAnimationSlot slot, float dt)
{
    pose_character(character, slot, dt, 0, 0);
}
