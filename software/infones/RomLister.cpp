#include <stdio.h>
#include <pico/stdlib.h>
#include <string.h>
#include "RomLister.h"
#include "FrensHelpers.h"
#include "NesRegion.h"

#include "ff.h"

// class to listing directories and .NES files on sd card
namespace Frens
{
	// Buffer must have sufficient bytes to contain directory contents
	RomLister::RomLister(void *buffer, size_t buffersize)
	{
		entries = (RomEntry *)buffer;
		max_entries = buffersize / sizeof(RomEntry);
	}

	RomLister::~RomLister()
	{
	}

	RomLister::RomEntry *RomLister::GetEntries()
	{
		return entries;
	}

	char *RomLister::FolderName()
	{
		return directoryname;
	}
	size_t RomLister::Count()
	{
		return numberOfEntries;
	}

	void RomLister::list(const char *directoryName)
	{
		FRESULT fr;
		numberOfEntries = 0;
		strcpy(directoryname, directoryName);
		FILINFO file;
		RomEntry tempEntry;
		if (directoryname == "")
		{
			return;
		}
		DIR dir;
		printf("chdir(%s)\n", directoryName);
		// for f_getcwd to work, set
		//   #define FF_FS_RPATH		2
		// in ffconf.c
		fr = f_chdir(directoryName);
		if (fr != FR_OK)
		{
			printf("Error changing dir: %d\n", fr);
			return;
		}
		printf("Listing %s\n", ".");

		FRESULT fod = f_opendir(&dir, ".");
		printf("f_opendir result: %d\n", fod);
		while (f_readdir(&dir, &file) == FR_OK && file.fname[0] && numberOfEntries < max_entries)
		{
			printf("  found: '%s' dir=%d\n", file.fname, (file.fattrib & AM_DIR) ? 1 : 0);
			if (strlen(file.fname) < ROMLISTER_MAXPATH && file.fname[0] != '.')
			{
				struct RomEntry romInfo;
				strcpy(romInfo.Path, file.fname);
				romInfo.IsDirectory = file.fattrib & AM_DIR;
				romInfo.Region = ' ';
				if (!romInfo.IsDirectory && Frens::cstr_endswith(romInfo.Path, ".nes"))
				{
					entries[numberOfEntries++] = romInfo;
				}
				else if (!romInfo.IsDirectory && Frens::cstr_endswith(romInfo.Path, ".NES"))
				{
					entries[numberOfEntries++] = romInfo;
				}
				else
				{
					if (romInfo.IsDirectory && strcmp(romInfo.Path, "System Volume Information") != 0 && strcmp(romInfo.Path, "SAVES") != 0 && strcmp(romInfo.Path, "EDFC") != 0)
					{
						entries[numberOfEntries++] = romInfo;
					}
				}
			}
		}
		printf("Total entries: %d\n", numberOfEntries);
		f_closedir(&dir);

		// Region letter for each ROM: 16 bytes per file, read once here so
		// nothing touches the card while the list is being drawn. Reading it
		// after the directory is closed keeps one FatFs object open at a time.
		for (size_t i = 0; i < numberOfEntries; i++)
		{
			if (entries[i].IsDirectory)
			{
				continue;
			}
			entries[i].Region = '?';
			FIL fil;
			if (f_open(&fil, entries[i].Path, FA_READ) == FR_OK)
			{
				unsigned char header[16];
				UINT read = 0;
				if (f_read(&fil, header, sizeof(header), &read) == FR_OK && read == sizeof(header))
				{
					entries[i].Region = NesRegionChar(NesRegionOf(header, entries[i].Path));
				}
				f_close(&fil);
			}
		}
		// (bubble) Sort
		if (numberOfEntries > 1)
		{
			for (int pass = 0; pass < numberOfEntries - 1; ++pass)
			{
				for (int j = 0; j < numberOfEntries - 1 - pass; ++j)
				{
					int result = 0;
					// Directories first in the list
					if (entries[j].IsDirectory && entries[j+1].IsDirectory == false ) {
						continue;
					}
					bool swap  = false;
					if (entries[j].IsDirectory == false && entries[j+1].IsDirectory)
					{
						swap = true;
					} else {
						result = strcasecmp(entries[j].Path, entries[j + 1].Path);
					}
					if (swap || result > 0)
					{						
						tempEntry = entries[j];
						entries[j] = entries[j + 1];
						entries[j + 1] = tempEntry;
					}
				}
			}
		}
		printf("Sort done\n");
	}
}
