// SPDX-License-Identifier: GPL-2.0-or-later
// Edge classification adapted from PPSSPP's GPU xBRZ shaders. See THIRD_PARTY_NOTICES.md.

uint readColoru(uvec2 p) { return read_source(p.y * sprite_width() + p.x); }
vec4 readColorf(uvec2 p) { return unpackUnorm4x8(readColoru(p)); }
vec4 premultiply(vec4 rgba) { return vec4(rgba.rgb * rgba.a, rgba.a); }
void writeColorf(ivec2 p, vec4 value) { write_scaled(p, value); }

// 4xBRZ shader - Copyright (C) 2014-2016 DeSmuME team (GPL2+)
// Hyllians xBR-vertex code and texel mapping
// Copyright (C) 2011/2016 Hyllian - sergiogdb@gmail.com
#define BLEND_ALPHA 1
#define BLEND_NONE 0
#define BLEND_NORMAL 1
#define BLEND_DOMINANT 2
#define LUMINANCE_WEIGHT 1.0
#define EQUAL_COLOR_TOLERANCE 30.0/255.0
#define STEEP_DIRECTION_THRESHOLD 2.2
#define DOMINANT_DIRECTION_THRESHOLD 3.6

// TODO: Replace this with something cheaper.
float DistYCbCr(vec4 pixA, vec4 pixB) {
	// https://en.wikipedia.org/wiki/YCbCr#ITU-R_BT.2020_conversion
	const vec3 K = vec3(0.2627, 0.6780, 0.0593);
	const vec3 cb = vec3(-.5 * K.r / (1.0 - K.b), -.5 * K.g / (1.0 - K.b), .5);
	const vec3 cr = vec3(.5, -.5 * K.g / (1.0 - K.r), -.5 * K.b / (1.0 - K.r));
	vec4 diff = pixA - pixB;
	vec3 YCbCr = vec3(dot(diff.rgb, K), dot(diff.rgb, cb), dot(diff.rgb, cr));
	YCbCr.x *= LUMINANCE_WEIGHT;
	float d = dot(YCbCr, YCbCr);
	return sqrt(pixA.a * pixB.a * d + diff.a * diff.a);
}

bool IsPixEqual(const vec4 pixA, const vec4 pixB) {
	return (DistYCbCr(pixA, pixB) < EQUAL_COLOR_TOLERANCE);
}

bool IsBlendingNeeded(const ivec4 blend) {
	ivec4 diff = blend - ivec4(BLEND_NONE, BLEND_NONE, BLEND_NONE, BLEND_NONE);
	return diff.x != 0 || diff.y != 0 || diff.z != 0 || diff.w != 0;
}

uint readInputu(uvec2 coord) {
	return readColoru(uvec2(clamp(ivec2(coord), ivec2(0, 0), ivec2(sprite_width(), sprite_height()) - 1)));
}

vec4 readInput(uvec2 coord) {
	return readColorf(uvec2(clamp(ivec2(coord), ivec2(0, 0), ivec2(sprite_width(), sprite_height()) - 1)));
}

// Zenju's xBRZ Scaler2x through Scaler6x use these coverage masks for the bottom-right
// corner. The other corners use rotations of the same masks.
#define COVERAGE_NONE 0
#define COVERAGE_ROUND 1
#define COVERAGE_DIAGONAL 2
#define COVERAGE_SHALLOW 3
#define COVERAGE_STEEP 4
#define COVERAGE_BOTH 5

float coverageShallow(ivec2 p, int last) {
    return clamp(0.25 + 0.5 * float(p.x - 2 * (last - p.y)), 0.0, 1.0);
}

float cornerCoverage(int mode, ivec2 p, int last) {
    const int size = int(output_scale);
    const int sum = p.x + p.y;
    switch (mode) {
    case COVERAGE_ROUND: {
        const float tip[5] = {0.21, 0.45, 0.68, 0.86, 0.97};
        const float adjacent[5] = {0.0, 0.0, 0.09, 0.23, 0.42};
        if (sum == 2 * last) return tip[size - 2];
        if (sum == 2 * last - 1) return adjacent[size - 2];
        if (size == 6 && sum == 2 * last - 2 && max(p.x, p.y) == last) return 0.06;
        return 0.0;
    }
    case COVERAGE_DIAGONAL: {
        const int distance = sum - (last + size / 2);
        if ((size & 1) == 0)
            return clamp(0.5 * float(distance + 1), 0.0, 1.0);
        // Odd sizes have two partially covered diagonals.
        if (distance < 0) return 0.0;
        if (distance == 0) return 0.125;
        if (distance == 1) return 0.875;
        return 1.0;
    }
    case COVERAGE_SHALLOW:
        return coverageShallow(p, last);
    case COVERAGE_STEEP:
        return coverageShallow(p.yx, last);
    case COVERAGE_BOTH:
        // These junction texels have their own weights in the combined masks.
        if (size == 2 && all_equal(p, ivec2(1, 1))) return 5.0 / 6.0;
        if (size == 4 && all_equal(p, ivec2(2, 2))) return 1.0 / 3.0;
        if (size == 5 && all_equal(p, ivec2(3, 3))) return 2.0 / 3.0;
        return max(coverageShallow(p, last), coverageShallow(p.yx, last));
    default:
        return 0.0;
    }
}

int rotatedNeighbor(int index, int rotation) {
    // Samples 1 through 8 form a clockwise ring around the centre.
    return 1 + ((index - 1 + 8 - 2 * rotation) & 7);
}

void writeScaledPixel(uvec2 sourceXY, const vec4 src[25], const uint v[9], ivec4 blendResult) {
    const int size = int(output_scale);
    const int last = size - 1;
    ivec2 destXY = ivec2(sourceXY * output_scale);
    vec4 center = premultiply(src[0]);
    if (!IsBlendingNeeded(blendResult)) {
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
                writeColorf(destXY + ivec2(x, y), center);
        return;
    }

    int modes[4] = {COVERAGE_NONE, COVERAGE_NONE, COVERAGE_NONE, COVERAGE_NONE};
    vec4 colors[4] = {center, center, center, center};
    for (int rotation = 0; rotation < 4; ++rotation) {
        int slot = (6 - rotation) & 3;
        if (blendResult[slot] == BLEND_NONE) continue;
        int right = rotatedNeighbor(1, rotation);
        int corner = rotatedNeighbor(2, rotation);
        int below = rotatedNeighbor(3, rotation);
        int belowLeft = rotatedNeighbor(4, rotation);
        int left = rotatedNeighbor(5, rotation);
        int above = rotatedNeighbor(7, rotation);
        int aboveRight = rotatedNeighbor(8, rotation);
        bool adjacentBlend =
            (blendResult[(slot + 3) & 3] != BLEND_NONE && !IsPixEqual(src[0], src[belowLeft])) ||
            (blendResult[(slot + 1) & 3] != BLEND_NONE && !IsPixEqual(src[0], src[aboveRight]));
        bool closedArc = IsPixEqual(src[belowLeft], src[below]) &&
            IsPixEqual(src[below], src[corner]) && IsPixEqual(src[corner], src[right]) &&
            IsPixEqual(src[right], src[aboveRight]) && !IsPixEqual(src[0], src[corner]);
        bool blend_line = blendResult[slot] == BLEND_DOMINANT || !(adjacentBlend || closedArc);
        colors[rotation] = premultiply(DistYCbCr(src[0], src[right]) <= DistYCbCr(src[0], src[below])
                                     ? src[right] : src[below]);
        if (!blend_line) {
            modes[rotation] = COVERAGE_ROUND;
            continue;
        }

        float acrossBottom = DistYCbCr(src[right], src[belowLeft]);
        float acrossRight = DistYCbCr(src[below], src[aboveRight]);
        bool shallow = STEEP_DIRECTION_THRESHOLD * acrossBottom <= acrossRight &&
            v[0] != v[belowLeft] && v[left] != v[belowLeft];
        bool steep = STEEP_DIRECTION_THRESHOLD * acrossRight <= acrossBottom &&
            v[0] != v[aboveRight] && v[above] != v[aboveRight];
        if (shallow && steep) modes[rotation] = COVERAGE_BOTH;
        else if (shallow) modes[rotation] = COVERAGE_SHALLOW;
        else if (steep) modes[rotation] = COVERAGE_STEEP;
        else modes[rotation] = COVERAGE_DIAGONAL;
    }

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            ivec2 local = ivec2(x, y);
            vec4 pixel = center;
            for (int rotation = 0; rotation < 4; ++rotation) {
                if (modes[rotation] != COVERAGE_NONE) {
                    pixel = mix(pixel, colors[rotation], cornerCoverage(modes[rotation], local, last));
                }
                local = ivec2(last - local.y, local.x);
            }
            writeColorf(destXY + ivec2(x, y), pixel);
        }
    }
}

void applyScaling(uvec2 origxy) {
	//    A1 B1 C1
	// A0 A  B  C C4
	// D0 D  E  F F4
	// G0 G  H  I I4
	//    G5 H5 I5

	uvec4 t1 = uvec4(origxy.x - 1, origxy.x, origxy.x + 1, origxy.y - 2); // A1 B1 C1
	uvec4 t2 = uvec4(origxy.x - 1, origxy.x, origxy.x + 1, origxy.y - 1); // A B C
	uvec4 t3 = uvec4(origxy.x - 1, origxy.x, origxy.x + 1, origxy.y + 0); // D E F
	uvec4 t4 = uvec4(origxy.x - 1, origxy.x, origxy.x + 1, origxy.y + 1); // G H I
	uvec4 t5 = uvec4(origxy.x - 1, origxy.x, origxy.x + 1, origxy.y + 2); // G5 H5 I5
	uvec4 t6 = uvec4(origxy.x - 2, origxy.y - 1, origxy.y, origxy.y + 1); // A0 D0 G0
	uvec4 t7 = uvec4(origxy.x + 2, origxy.y - 1, origxy.y, origxy.y + 1); // C4 F4 I4

	//---------------------------------------
	// Input Pixel Mapping:    |21|22|23|
	//                       19|06|07|08|09
	//                       18|05|00|01|10
	//                       17|04|03|02|11
	//                         |15|14|13|

	uint v[9];
	v[0] = readInputu(t3.yw);
	v[1] = readInputu(t3.zw);
	v[2] = readInputu(t4.zw);
	v[3] = readInputu(t4.yw);
	v[4] = readInputu(t4.xw);
	v[5] = readInputu(t3.xw);
	v[6] = readInputu(t2.xw);
	v[7] = readInputu(t2.yw);
	v[8] = readInputu(t2.zw);

	vec4 src[25];

	src[21] = readInput(t1.xw);
	src[22] = readInput(t1.yw);
	src[23] = readInput(t1.zw);
	src[ 6] = unpackUnorm4x8(v[6]);
	src[ 7] = unpackUnorm4x8(v[7]);
	src[ 8] = unpackUnorm4x8(v[8]);
	src[ 5] = unpackUnorm4x8(v[5]);
	src[ 0] = unpackUnorm4x8(v[0]);
	src[ 1] = unpackUnorm4x8(v[1]);
	src[ 4] = unpackUnorm4x8(v[4]);
	src[ 3] = unpackUnorm4x8(v[3]);
	src[ 2] = unpackUnorm4x8(v[2]);
	src[15] = readInput(t5.xw);
	src[14] = readInput(t5.yw);
	src[13] = readInput(t5.zw);
	src[19] = readInput(t6.xy);
	src[18] = readInput(t6.xz);
	src[17] = readInput(t6.xw);
	src[ 9] = readInput(t7.xy);
	src[10] = readInput(t7.xz);
	src[11] = readInput(t7.xw);

	ivec4 blendResult = ivec4(BLEND_NONE, BLEND_NONE, BLEND_NONE, BLEND_NONE);

	// Preprocess corners
	// Pixel Tap Mapping: --|--|--|--|--
	//                    --|--|07|08|--
	//                    --|05|00|01|10
	//                    --|04|03|02|11
	//                    --|--|14|13|--
	// Corner (1, 1)
	if ( ((v[0] == v[1] && v[3] == v[2]) || (v[0] == v[3] && v[1] == v[2])) == false) {
		float dist_03_01 = DistYCbCr(src[ 4], src[ 0]) + DistYCbCr(src[ 0], src[ 8]) + DistYCbCr(src[14], src[ 2]) + DistYCbCr(src[ 2], src[10]) + (4.0 * DistYCbCr(src[ 3], src[ 1]));
		float dist_00_02 = DistYCbCr(src[ 5], src[ 3]) + DistYCbCr(src[ 3], src[13]) + DistYCbCr(src[ 7], src[ 1]) + DistYCbCr(src[ 1], src[11]) + (4.0 * DistYCbCr(src[ 0], src[ 2]));
		bool dominantGradient = (DOMINANT_DIRECTION_THRESHOLD * dist_03_01) < dist_00_02;
		blendResult[2] = ((dist_03_01 < dist_00_02) && (v[0] != v[1]) && (v[0] != v[3])) ? ((dominantGradient) ? BLEND_DOMINANT : BLEND_NORMAL) : BLEND_NONE;
	}

	// Pixel Tap Mapping: --|--|--|--|--
	//                    --|06|07|--|--
	//                    18|05|00|01|--
	//                    17|04|03|02|--
	//                    --|15|14|--|--
	// Corner (0, 1)
	if ( ((v[5] == v[0] && v[4] == v[3]) || (v[5] == v[4] && v[0] == v[3])) == false) {
		float dist_04_00 = DistYCbCr(src[17], src[ 5]) + DistYCbCr(src[ 5], src[ 7]) + DistYCbCr(src[15], src[ 3]) + DistYCbCr(src[ 3], src[ 1]) + (4.0 * DistYCbCr(src[ 4], src[ 0]));
		float dist_05_03 = DistYCbCr(src[18], src[ 4]) + DistYCbCr(src[ 4], src[14]) + DistYCbCr(src[ 6], src[ 0]) + DistYCbCr(src[ 0], src[ 2]) + (4.0 * DistYCbCr(src[ 5], src[ 3]));
		bool dominantGradient = (DOMINANT_DIRECTION_THRESHOLD * dist_05_03) < dist_04_00;
		blendResult[3] = ((dist_04_00 > dist_05_03) && (v[0] != v[5]) && (v[0] != v[3])) ? ((dominantGradient) ? BLEND_DOMINANT : BLEND_NORMAL) : BLEND_NONE;
	}

	// Pixel Tap Mapping: --|--|22|23|--
	//                    --|06|07|08|09
	//                    --|05|00|01|10
	//                    --|--|03|02|--
	//                    --|--|--|--|--
	// Corner (1, 0)
	if ( ((v[7] == v[8] && v[0] == v[1]) || (v[7] == v[0] && v[8] == v[1])) == false) {
		float dist_00_08 = DistYCbCr(src[ 5], src[ 7]) + DistYCbCr(src[ 7], src[23]) + DistYCbCr(src[ 3], src[ 1]) + DistYCbCr(src[ 1], src[ 9]) + (4.0 * DistYCbCr(src[ 0], src[ 8]));
		float dist_07_01 = DistYCbCr(src[ 6], src[ 0]) + DistYCbCr(src[ 0], src[ 2]) + DistYCbCr(src[22], src[ 8]) + DistYCbCr(src[ 8], src[10]) + (4.0 * DistYCbCr(src[ 7], src[ 1]));
		bool dominantGradient = (DOMINANT_DIRECTION_THRESHOLD * dist_07_01) < dist_00_08;
		blendResult[1] = ((dist_00_08 > dist_07_01) && (v[0] != v[7]) && (v[0] != v[1])) ? ((dominantGradient) ? BLEND_DOMINANT : BLEND_NORMAL) : BLEND_NONE;
	}

	// Pixel Tap Mapping: --|21|22|--|--
	//                    19|06|07|08|--
	//                    18|05|00|01|--
	//                    --|04|03|--|--
	//                    --|--|--|--|--
	// Corner (0, 0)
	if ( ((v[6] == v[7] && v[5] == v[0]) || (v[6] == v[5] && v[7] == v[0])) == false) {
		float dist_05_07 = DistYCbCr(src[18], src[ 6]) + DistYCbCr(src[ 6], src[22]) + DistYCbCr(src[ 4], src[ 0]) + DistYCbCr(src[ 0], src[ 8]) + (4.0 * DistYCbCr(src[ 5], src[ 7]));
		float dist_06_00 = DistYCbCr(src[19], src[ 5]) + DistYCbCr(src[ 5], src[ 3]) + DistYCbCr(src[21], src[ 7]) + DistYCbCr(src[ 7], src[ 1]) + (4.0 * DistYCbCr(src[ 6], src[ 0]));
		bool dominantGradient = (DOMINANT_DIRECTION_THRESHOLD * dist_05_07) < dist_06_00;
		blendResult[0] = ((dist_05_07 < dist_06_00) && (v[0] != v[5]) && (v[0] != v[7])) ? ((dominantGradient) ? BLEND_DOMINANT : BLEND_NORMAL) : BLEND_NONE;
	}

    writeScaledPixel(origxy, src, v, blendResult);
}

void scale_sprite(uvec2 thread_position) {
    uvec2 p = thread_position;
    if (p.x < sprite_width() && p.y < sprite_height())
        applyScaling(p);
}
