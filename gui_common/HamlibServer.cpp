/*
  Copyright (c) 2017,2025,2026 Matthew H. Reilly (kb1vc)
  All rights reserved.

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions are
  met:

  Redistributions of source code must retain the above copyright
  notice, this list of conditions and the following disclaimer.
  Redistributions in binary form must reproduce the above copyright
  notice, this list of conditions and the following disclaimer in
  the documentation and/or other materials provided with the
  distribution.

  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
  "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
  A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
  HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
  SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
  LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
  DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
  THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
  (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
  OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include "HamlibServer.hpp"
#include "HamlibHandler.hpp"
#include "HamlibListener.hpp"

#include <QMessageBox>
#include <hamlib/rig.h>
#include <unistd.h>

namespace GUISoDa {
  HamlibServer::HamlibServer(QObject * parent, int _port_num) :
    QTcpServer(parent), port_num(_port_num)  {

    handler_p = new HamlibHandler(this);
  }
  
  HamlibServer::~HamlibServer() {

    emit stopListeners();

    // Entries that have already finished and been deleteLater()'d are
    // null QPointers -- skip them.  Live listeners get wait()'d so their
    // run() returns cleanly before the server disappears.
    for(auto & l : listener_list) {
      if(!l.isNull()) l->wait();
    }
  }

  bool HamlibServer::start() {
    if( !this->listen( QHostAddress::LocalHost, port_num ) ) {
      QMessageBox::critical( (QWidget *)this->parent(), tr("Error!"), tr("Cannot listen to port %1").arg(port_num) );
    }

    return true; 
  }

  void HamlibServer::incomingConnection(qintptr descriptor) {
    // Prune entries whose listener has already been deleted (QPointer
    // became null when the deleteLater() queued from `finished` ran) or
    // has finished its run() but not yet been reaped.  Without pruning,
    // the list only grows, and the cap check below would quickly refuse
    // every new client even after old ones disconnected.
    for(auto it = listener_list.begin(); it != listener_list.end(); ) {
      if(it->isNull() || (*it)->isFinished()) {
	it = listener_list.erase(it);
      } else {
	++it;
      }
    }

    // Cap on concurrent rigctld clients.  A local peer that opens TCP
    // connections in a loop would otherwise spawn one QThread and one
    // QTcpSocket per connection until the GUI ran out of file descriptors
    // or memory.  Legitimate rigctld usage is a single client; 8 is a
    // generous ceiling.
    if(listener_list.size() >= kMaxListeners) {
      std::cerr << "HamlibServer: refusing connection -- "
		<< listener_list.size()
		<< " listeners already active (cap "
		<< kMaxListeners
		<< "). Close an existing rigctld client to free a slot."
		<< std::endl;
      ::close(static_cast<int>(descriptor));
      return;
    }

    // create a new listener
    HamlibListener * listener = new HamlibListener(descriptor, handler_p, this);

    // make sure the thread terminates itself
    connect(listener, SIGNAL(finished()), listener, SLOT(deleteLater()));
    connect(this, SIGNAL(stopListeners()), listener, SLOT(setFinished()));

    listener_list.push_back(QPointer<HamlibListener>(listener));

    listener->start(); // start the thread -- it will wait for data from the client.
  }
}
