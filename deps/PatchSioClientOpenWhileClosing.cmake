# Copyright 2026 Metaversal Corporation
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Idempotent patch for socket.io-client-cpp (internal/sio_client_impl.cpp).
#
# Closing a client while its connection was still opening hung sync_close(), then
# aborted the program. on_open() saw con_closing and called close(), but returned
# before storing the connection in m_con. close_impl() closes m_con, found it
# empty, and left the WebSocket open, so the io_service never drained and the
# join in sync_close() never returned. The server's next ping then reached
# on_ping(), whose send() on the empty m_con throws on the network thread, where
# nothing catches it.
#
# Store the connection before closing it, and send the pong through the overload
# that reports an error instead of throwing, as send_impl() already does.

if (NOT DEFINED SIO_CLIENT_IMPL_CPP)
   message (FATAL_ERROR "SIO_CLIENT_IMPL_CPP is not set")
endif ()
if (NOT EXISTS "${SIO_CLIENT_IMPL_CPP}")
   message (FATAL_ERROR "SIO_CLIENT_IMPL_CPP not found: ${SIO_CLIENT_IMPL_CPP}")
endif ()

file (READ "${SIO_CLIENT_IMPL_CPP}" _sio)
set (_changed FALSE)

# Single-line anchors, so the file's line endings do not matter. A missing anchor
# stops the build: a silently skipped patch would bring the hang back.

set (_open_old "LOG(\"Connection opened while closing.\" << endl);")
set (_open_new "m_con = con; LOG(\"Connection opened while closing.\" << endl);")

string (FIND "${_sio}" "${_open_new}" _at)
if (_at EQUAL -1)
   string (FIND "${_sio}" "${_open_old}" _at)
   if (_at EQUAL -1)
      message (FATAL_ERROR "on_open anchor not found in ${SIO_CLIENT_IMPL_CPP}")
   endif ()
   string (REPLACE "${_open_old}" "${_open_new}" _sio "${_sio}")
   set (_changed TRUE)
endif ()

set (_ping_old "this->m_client.send(this->m_con, *payload, frame::opcode::text);")
set (_ping_new "lib::error_code ec; this->m_client.send(this->m_con, *payload, frame::opcode::text, ec);")

string (FIND "${_sio}" "${_ping_new}" _at)
if (_at EQUAL -1)
   string (FIND "${_sio}" "${_ping_old}" _at)
   if (_at EQUAL -1)
      message (FATAL_ERROR "on_ping anchor not found in ${SIO_CLIENT_IMPL_CPP}")
   endif ()
   string (REPLACE "${_ping_old}" "${_ping_new}" _sio "${_sio}")
   set (_changed TRUE)
endif ()

if (_changed)
   file (WRITE "${SIO_CLIENT_IMPL_CPP}" "${_sio}")
   message (STATUS "Patched ${SIO_CLIENT_IMPL_CPP} (open-while-closing)")
endif ()
