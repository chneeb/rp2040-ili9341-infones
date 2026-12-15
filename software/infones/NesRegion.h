//
//  NesRegion.h
//
//  Reading the TV region out of a 16 byte iNES header.
//
//  Shared by the emulator side, which uses it to decide the frame period and
//  the sound rate, and the ROM menu, which uses it to label the list. One copy
//  of the bit twiddling so the two can never disagree about a file.
//
//  Came from the old Circle port (removed 2026-12-14).
//
//  Deliberately free of platform and InfoNES headers - it is handed a raw
//  16 bytes and knows nothing else.
//
#pragma once

enum TNesRegion
{
	NesRegionUnknown,	// iNES 1.0: the header does not reliably say
	NesRegionNTSC,
	NesRegionPAL,
	NesRegionMulti,
	NesRegionDendy
};

// pHeader must point at the first 16 bytes of the file.
//
// Only a NES 2.0 header is believed. iNES 1.0 does have a PAL bit, at byte 9
// bit 0, but practically every dump in existence leaves it clear whatever the
// game is - so reading it would confidently mislabel PAL ROMs as NTSC far more
// often than it would help. Unknown is the honest answer and the safe one:
// nothing downstream changes behaviour on it.
//
// NES 2.0 is byte 7 bits 2-3 == 2, and then byte 12 bits 0-1 carry the region.
static inline enum TNesRegion NesRegionFromHeader (const unsigned char *pHeader)
{
	if (((pHeader[7] >> 2) & 3) != 2)
	{
		return NesRegionUnknown;
	}

	switch (pHeader[12] & 3)
	{
	case 0:		return NesRegionNTSC;
	case 1:		return NesRegionPAL;
	case 2:		return NesRegionMulti;
	default:	return NesRegionDendy;
	}
}

// For an iNES 1.0 header, the file name: the release tags dump sets put in
// parentheses, as fceumm does it (ines.c). "(E)", "(Europe)", "(PAL)",
// "(Germany)", "(Australia)" and the like mean PAL; a group that also names
// USA, Japan or World ("(USA, Europe)") does not, since those carts are
// NTSC-timed or work on both. Anything else stays Unknown.
static inline int NesRegionTagIs_ (const char *p, const char *pEnd, const char *pTag)
{
	while (p < pEnd && *pTag)
	{
		char c = *p++, t = *pTag++;
		if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
		if (t >= 'A' && t <= 'Z') t += 'a' - 'A';
		if (c != t) return 0;
	}
	return p == pEnd && !*pTag;
}

static inline enum TNesRegion NesRegionFromName (const char *pName)
{
	static const char *const PalTags[] = {
		"E", "Europe", "PAL", "A", "Australia", "UK", "F", "France",
		"G", "Germany", "I", "Italy", "S", "Spain", "Sw", "Sweden",
		"Scandinavia", "Netherlands", 0 };
	static const char *const NtscTags[] = { "U", "USA", "J", "Japan", "World", "JU", "UE", 0 };

	if (!pName) return NesRegionUnknown;
	for (const char *p = pName; *p; p++)
	{
		if (*p != '(') continue;
		int pal = 0, ntsc = 0;
		const char *q = p + 1;
		for (;;)	// tokens separated by ',' up to ')'
		{
			while (*q == ' ') q++;
			const char *t = q;
			while (*q && *q != ',' && *q != ')') q++;
			const char *e = q;
			while (e > t && e[-1] == ' ') e--;
			for (int i = 0; PalTags[i]; i++) pal |= NesRegionTagIs_(t, e, PalTags[i]);
			for (int i = 0; NtscTags[i]; i++) ntsc |= NesRegionTagIs_(t, e, NtscTags[i]);
			if (*q != ',') break;
			q++;
		}
		if (*q != ')') return NesRegionUnknown;	// unclosed
		if (pal && !ntsc) return NesRegionPAL;
		p = q;
	}
	return NesRegionUnknown;
}

// The header if it says, else the name.
static inline enum TNesRegion NesRegionOf (const unsigned char *pHeader, const char *pName)
{
	enum TNesRegion r = NesRegionFromHeader(pHeader);
	return r != NesRegionUnknown ? r : NesRegionFromName(pName);
}

// One character for the ROM list. '?' rather than 'N' for an iNES 1.0 header:
// calling an unknown region NTSC would hide exactly the case worth seeing,
// which is a PAL game the header never admitted to.
static inline char NesRegionChar (enum TNesRegion Region)
{
	switch (Region)
	{
	case NesRegionNTSC:	return 'N';
	case NesRegionPAL:	return 'P';
	case NesRegionMulti:	return 'M';
	case NesRegionDendy:	return 'D';
	default:		return '?';
	}
}
