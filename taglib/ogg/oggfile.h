/***************************************************************************
    copyright            : (C) 2002 - 2008 by Scott Wheeler
    email                : wheeler@kde.org
 ***************************************************************************/

/***************************************************************************
 *   This library is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU Lesser General Public License version   *
 *   2.1 as published by the Free Software Foundation.                     *
 *                                                                         *
 *   This library is distributed in the hope that it will be useful, but   *
 *   WITHOUT ANY WARRANTY; without even the implied warranty of            *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU     *
 *   Lesser General Public License for more details.                       *
 *                                                                         *
 *   You should have received a copy of the GNU Lesser General Public      *
 *   License along with this library; if not, write to the Free Software   *
 *   Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA         *
 *   02110-1301  USA                                                       *
 *                                                                         *
 *   Alternatively, this file is available under the Mozilla Public        *
 *   License Version 1.1.  You may obtain a copy of the License at         *
 *   http://www.mozilla.org/MPL/                                           *
 ***************************************************************************/

#include "taglib_export.h"
#include "tfile.h"
#include "tbytevectorlist.h"

#ifndef TAGLIB_OGGFILE_H
#define TAGLIB_OGGFILE_H

namespace TagLib {

  //! A namespace for the classes used by Ogg-based metadata files

  namespace Ogg {

    class PageHeader;

    //! An implementation of TagLib::File with some helpers for Ogg based formats

    /*!
     * This is an implementation of Ogg file page and packet rendering and is of
     * use to Ogg based formats.  While the API is small this handles the
     * non-trivial details of breaking up an Ogg stream into packets and makes
     * these available (via subclassing) to the codec meta data implementations.
     */

    class TAGLIB_EXPORT File : public TagLib::File
    {
    public:
      virtual ~File();

      /*!
       * Returns the packet contents for the i-th packet (starting from zero)
       * in the Ogg bitstream.
       *
       * \warning This requires reading at least the packet header for every page
       * up to the requested page.
       */
      ByteVector packet(unsigned int i);

      /*!
       * Sets the packet with index \a i to the value \a p.
       */
      void setPacket(unsigned int i, const ByteVector &p);

      /*!
       * Returns a pointer to the PageHeader for the first page in the stream or
       * null if the page could not be found.
       */
      const PageHeader *firstPageHeader();

      /*!
       * Returns a pointer to the PageHeader for the last page in the stream or
       * null if the page could not be found.
       */
      const PageHeader *lastPageHeader();

      /*!
       * Returns the total number of bytes occupied by the pages of the
       * logical stream selected for this file.
       *
       * In the default single-stream mode (the constructors without a serial
       * number) this is the length of the underlying file.  When the file was
       * constructed with an explicit stream \a serial, only the pages carrying
       * that serial number are counted; pages belonging to other logical
       * streams in a multiplexed Ogg file are excluded.
       */
      long streamPageBytes();

      virtual bool save();

    protected:
      /*!
       * Constructs an Ogg file from \a file.
       *
       * \note This constructor is protected since Ogg::File shouldn't be
       * instantiated directly but rather should be used through the codec
       * specific subclasses.
       */
      File(FileName file);

      /*!
       * Constructs an Ogg file from \a stream.
       *
       * \note This constructor is protected since Ogg::File shouldn't be
       * instantiated directly but rather should be used through the codec
       * specific subclasses.
       *
       * \note TagLib will *not* take ownership of the stream, the caller is
       * responsible for deleting it after the File object.
       */
      File(IOStream *stream);

      /*!
       * Constructs an Ogg file restricted to the logical stream identified by
       * \a serial.  Every operation on packets, page headers and \ref save()
       * then applies to that logical stream only; pages of other serials are
       * indexed for rewriting but are never modified or renumbered.
       *
       * \note The supported input is a finite, seekable, readable and
       * writable Ogg file whose BOS pages are clustered at the beginning,
       * whose serial numbers are unique and whose selected stream has
       * continuous page sequence numbers from zero through its EOS page.
       */
      File(FileName file, unsigned int serial);

      /*!
       * Constructs an Ogg file from \a stream restricted to the logical stream
       * identified by \a serial.  See the FileName overload for the supported
       * layout and semantics.
       *
       * \note TagLib will *not* take ownership of the stream, the caller is
       * responsible for deleting it after the File object.
       */
      File(IOStream *stream, unsigned int serial);

      /*!
       * Returns true if this instance was constructed with an explicit logical
       * stream serial and therefore operates on a single multiplexed stream.
       */
      bool serialSelected() const;

    private:
      File(const File &);
      File &operator=(const File &);

      /*!
       * Reads the pages from the beginning of the file until enough to compose
       * the requested packet.
       */
      bool readPages(unsigned int i);

      /*!
       * Writes the requested packet to the file.
       */
      void writePacket(unsigned int i, const ByteVector &packet);

      /*!
       * Scans every physical Ogg page once, records its header and, in serial
       * mode, builds the ordered list of pages belonging to the selected
       * logical stream.  Only page headers and segment tables are read; page
       * bodies are read on demand.
       */
      bool indexSerialStream();

      /*!
       * Rebuilds the in-memory serial index after a save or when it has not
       * been built yet.
       */
      bool ensureSerialIndex();

      /*!
       * Drops all cached serial index state and cached page headers.
       */
      void invalidateSerialIndex();

      /*!
       * Validates the structure of the selected logical stream and, on
       * success, describes the header pages that the serial-aware save must
       * replace.
       */
      bool validateSerialLayout(int &headerPageCount);

      /*!
       * Serial-aware save: replaces the selected stream's comment/setup header
       * pages, splices the new pages into the interleaved physical file while
       * leaving every foreign page byte untouched, and updates sequence
       * numbers and checksums of the selected stream's audio pages.
       */
      bool saveSerialStream();

      /*!
       * Patches the page sequence number and Ogg checksum of the page at
       * \a pageOffset without touching any other byte of the page.
       */
      void patchPageSequenceAndChecksum(long pageOffset, int pageSize,
                                        int newSequence);

      /*!
       * Assembles packet \a i from the currently indexed page list.
       */
      ByteVector assemblePacket(unsigned int i);

      class FilePrivate;
      FilePrivate *d;
    };

  }  // namespace Ogg
}  // namespace TagLib

#endif
