/*
	Audio File Library
	Copyright (C) 2024, Audio File Library contributors

	This library is free software; you can redistribute it and/or
	modify it under the terms of the GNU Lesser General Public
	License as published by the Free Software Foundation; either
	version 2.1 of the License, or (at your option) any later version.

	This library is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
	Lesser General Public License for more details.

	You should have received a copy of the GNU Lesser General Public
	License along with this library; if not, write to the
	Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
	Boston, MA  02110-1301  USA
*/

/*
	splice.cpp

	Public interface for in-place insertion and deletion of PCM
	frames within an editable audio file.
*/

#include "config.h"

#include "FileHandle.h"
#include "Track.h"
#include "afinternal.h"
#include "audiofile.h"
#include "util.h"

int afSpliceFrames(AFfilehandle file, int track, AFframecount start,
	AFframecount eraseFrames, const void *insertPCM,
	AFframecount insertFrames)
{
	if (!_af_filehandle_ok(file))
		return AF_FAIL;

	if (!file->m_editCapable)
	{
		_af_error(AF_BAD_ACCMODE,
			"file is not open for in-place editing (use mode \"r+\")");
		return AF_FAIL;
	}

	return file->spliceFrames(track, start, eraseFrames, insertPCM,
		insertFrames);
}
