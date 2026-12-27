/*
Copyright (c) 2012,2013,2014,2019, 2025, 2026 Matthew H. Reilly (kb1vc)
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

#pragma once

#include "SoDaBase.hxx"

#include <string>
#include "Debug.hxx"
#include <thread>
#include <chrono>
#include <mutex>
#include <memory>
#include <condition_variable>

#include <SoDa/MailBox.hxx>

// NOTE: this header deliberately does NOT include "version.h".
// Earlier the Thread ctor had a default argument of
// std::string(SoDaRadio_VERSION), which forced every translation unit
// that pulled in SoDaThread.hxx (20+ files, transitively most of the
// radio) to rebuild whenever the git hash moved.  The version-baked-in
// ctor is now a plain one-arg overload (see the two declarations
// below) whose implementation lives in SoDaThread.cxx, where
// version.h is included in exactly one place.
 /**
  * @file SoDaThread.hxx
  * The Baseclass for all SoDa thread objects.  These are used for
  * blocks that wait on messages from the message rings, and act on
  * them.  A SoDaThread subscribes to message rings, and exports 
  * a "run" method.
  *
  *
  * @author Matt Reilly (kb1vc)
  *
  */


namespace SoDa {
  
  class BaseMBox; 
  class Command;

  class Thread;
  typedef std::shared_ptr<Thread> ThreadPtr;
  typedef std::weak_ptr<Thread> ThreadWeakPtr;
  
  /**
   * The Thread baseclass for all SoDa thread objects.
   *
   * @class SoDa::Thread
   *
   * The SoDaThread baseclass simplifies interaction with threads.
   * Since SoDa thread objects aren't created and destroyed very often,
   * we don't need many bells and whistles here.  Just the ability to
   * start a thread a join a thread.
   *
   * All threads, however, must declare a "run" function, and handlers
   * for three types of SoDa::Command objects (GET, SET, and REPort)
   */
  class Thread : public Base, public Debug {
  protected:
    
    /**
     * @brief make the thread object.  Register it by name and stamp
     * it with the SoDaRadio build version, so ThreadRegistry can test
     * every participating thread against the current SoDaServer
     * version.
     *
     * @param oname The name of the thread.
     *
     * This is the normal entry point for every derived class and is
     * what all current callers use.  Its implementation (in
     * SoDaThread.cxx) delegates to the two-argument form below with
     * SoDaRadio_VERSION baked in, so the macro's expansion happens in
     * exactly one translation unit -- the one that includes
     * "version.h".  Keeping the expansion out of the header is what
     * frees the rest of the radio from a version.h dependency.
     *
     * This constructor is only called by derived types.
     */
    Thread(const std::string & oname);

    /**
     * @brief two-arg form kept as the primary ctor; the one-arg form
     * above forwards to this with the build-time version string.
     * Call this directly only if you need to inject a non-default
     * version (there are no such call sites today).
     *
     * @param oname   The name of the thread.
     * @param version Version string, format "M.m.p".
     */
    Thread(const std::string & oname, const std::string & version);

  public:
    void registerThread(SoDa::ThreadPtr me);
    
    /**
     * @brief the creator of this thread may offer one or more mailboxes
     * to this object.  The thread may "subscribe" to the mailboxes as it
     * chooses.  
     * 
     * @param mailboxes A list of all mailboxes that we know about.
     */
    virtual void subscribeToMailBoxes(const std::vector<MailBoxBasePtr> & mailboxes) = 0;
  public:
    
    void operator() () {
      // we woke up with a "start" or "join" call
      outerRun();
    }

    /**
     * Execute the thread's run loop. 
     */
    void start() {
      thread_ptr = std::unique_ptr<std::thread>(new std::thread(&SoDa::Thread::outerRun, this));
    }

    /**
     * more properly "Wait for this thread to exit its run loop".
     * returns after the thread has received a STOP message.
     */
    void join() {
      thread_ptr->join(); 
    }

    /**
     * Each thread object must define its "run" loop.  This loop
     * exits only when the thread has received a STOP command on
     * one of its command mailboxes.
     */
    virtual void run() {
      std::cerr << "Thread " << getObjName() << " has no run method\n";
    }

    /**
     * Execute (dispatch) a message removed from the command stream to one
     * of the basic Command handler functions.
     *
     * This sequence appears in so many of the instances of Thread that it
     * was factored out. 
     * 
     * @param cmd the command message to be handled
     */
    void execCommand(CommandPtr cmd);
    
    /**
     * optional method to handle "GET" commands -- commands that request a response
     */
    virtual void execGetCommand(CommandPtr cmd) { (void) cmd; }

    /**
     * optional method to handle "SET" commands -- commands that set internal state in the object.
     */
    virtual void execSetCommand(CommandPtr cmd) { (void) cmd; }

    /**
     * optional method that reports status or the result of some action. 
     */
    virtual void execRepCommand(CommandPtr cmd) { (void) cmd; } 

    /**
     * optional method that performs cleanup -- may not delete. 
     */
    virtual void shutDown() {
      return; 
    }

    void sleep_ms(unsigned int milliseconds) {
      std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
    }
    void sleep_us(unsigned int microseconds) {
      std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
    }

    /**
     * @brief Get the process/thread ID for this thread -- helps with
     * figuring out who caused a segfault
     *
     * @return the process ID reported by sysgettid;
     */ 
    uint32_t getID();
    
  protected:
    /**
     * A pointer to ourself
     */
    std::weak_ptr<Thread> self;

  private:
    /**
     * This is the actual thread object -- 
     */
    std::unique_ptr<std::thread> thread_ptr;

    
    /**
     * the run method that is called by the thread handler.
     * This method wraps the thread objects run loop in an exception
     * handler so that we can do something useful with it. 
     *
     * We call the subclass's "run" method inside a wrapper that can 
     * give us some limited information about what happened. 
     */
    void outerRun();
    
    static void sigsegHandler(int sig);
    
    void hookSigSeg();

    std::string version; 
  };

  class MissingMailBox : public SDR::Exception {
  public:
    MissingMailBox(const std::string & mbox_name, BasePtr thrower) :
      SDR::Exception(SoDa::Format("Mailbox %0 could not be found.").addS(mbox_name).str(),
		       thrower)
    {
    }
  };
  
}


