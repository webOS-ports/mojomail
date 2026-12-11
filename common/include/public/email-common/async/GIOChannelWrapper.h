// @@@LICENSE
//
//      Copyright (c) 2010-2013 LG Electronics, Inc.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// LICENSE@@@

#ifndef GIOCHANNELWRAPPER_H_
#define GIOCHANNELWRAPPER_H_

#include <glib.h>
#include "CommonDefs.h"
#include "core/MojSignal.h"
#include "async/AsyncIOChannel.h"
#include "stream/BaseOutputStream.h"
#include "stream/BaseInputStream.h"

/**
 * /brief
 * Wrapper for GIOChannel
 */
class GIOChannelWrapper : public AsyncIOChannel
{
public:
	// Open an IO channel for a file
	static MojRefCountedPtr<AsyncIOChannel> CreateFileIOChannel(const char* filename, const char* mode);

	// Wrap an already-open descriptor; the channel closes it.
	static MojRefCountedPtr<AsyncIOChannel> CreateFileIOChannelFromFD(int fd);

	void Shutdown() override;

	// Non-virtual, so the destructor can shut the channel down without relying
	// on dynamic dispatch (which is already gone by the time ~GIOChannelWrapper
	// runs, and would silently skip a subclass override).
	void ShutdownChannel();
	
	size_t Read(char* dst, size_t count, bool& eof) override;
	size_t Write(const char* src, size_t count) override;
	
	const InputStreamPtr&		GetInputStream() override;
	const OutputStreamPtr&		GetOutputStream() override;
	
	virtual int GetFD() const;
	virtual void Status(MojObject& status) const;

protected:
	GIOChannelWrapper(GIOChannel* channel);
	~GIOChannelWrapper() override;
	
	static gboolean ChannelCallback(GIOChannel* channel, GIOCondition cond, gpointer data);
	
	virtual void ErrorOrEOF();

	void SetWatchReadable(bool watch) override;
	void SetWatchWriteable(bool watch) override;

	// m_readers, m_writers, m_closed and m_exception are AsyncIOChannel's;
	// copies here hid them, so IsClosed() stayed false after Close() and
	// the status always showed no readers or writers.
	GIOChannel*		m_channel;
	guint			m_watchReadId;
	guint			m_watchWriteId;
};

class GIOChannelWrapperFactory : public AsyncIOChannelFactory
{
public:
	GIOChannelWrapperFactory();
	~GIOChannelWrapperFactory() override;
	
	MojRefCountedPtr<AsyncIOChannel> OpenFile(const char* filename, const char* mode) override;
	MojRefCountedPtr<AsyncIOChannel> OpenFileDescriptor(int fd) override;
};

#endif /*GIOCHANNELWRAPPER_H_*/
