#include "SoDaThread.hxx"
#include "ThreadID.hxx"
#include "SoDaThreadRegistry.hxx"
#include "Command.hxx"
#include "Debug.hxx"
// Pulled from Version.hxx (not "version.h" directly) so this file
// stops recompiling on every git-hash bump.  See src/Version.cxx for
// the one TU that actually touches the macro expansion.
#include "Version.hxx"

#include <string>
#include <SoDa/Format.hxx>
#include <SoDa/MailBox.hxx>

#include <sys/types.h>
#include <unistd.h>
#include <sys/syscall.h>

extern "C" {
#include <signal.h>
#include <stdio.h>
#include <unistd.h>
#include <pthread.h>
}


// One-arg form: supply the build-time SoDaRadio version as the
// version string.  This is the overload every derived class uses.
// We call SoDa::getVersion() (from Version.hxx) rather than expanding
// the SoDaRadio_VERSION macro here, so this .cxx no longer needs
// "version.h" either -- the macro expansion is confined to Version.cxx.
SoDa::Thread::Thread(const std::string & oname)
  : SoDa::Thread(oname, SoDa::getVersion()) {
}

SoDa::Thread::Thread(const std::string & oname, const std::string & version) : SoDa::Base(oname), Debug(oname), version(version) {
  thread_ptr = nullptr;

}

void SoDa::Thread::registerThread(SoDa::ThreadPtr me) {
  me->registerSelf(me);
  SoDa::ThreadRegistry::addThread(me, version);

}

void SoDa::Thread::execCommand(CommandPtr cmd) 
{
  switch (cmd->cmd) {
  case Command::GET:
    execGetCommand(cmd); 
    break;
  case Command::SET:
    execSetCommand(cmd); 
    break; 
  case Command::REP:
    execRepCommand(cmd); 
    break;
  default:
    break; 
  }
}

uint32_t SoDa::Thread::getID() {
  return SoDa::currentThreadID();
}
void  SoDa::Thread::outerRun() {
  
  hookSigSeg();
  debugMsg(SoDa::Format("%0::outerRun pid %1 starting\n")
	   .addS(getObjName())
	   .addU(getID())
	   .str());

  try {
    run(); 
  }
  catch (SoDa::SDR::Exception exc) {
    std::cerr << getObjName() << " caught " << exc.toString() << std::endl;
  }
  catch (SoDa::SDR::Exception * exc) {
    std::cerr << getObjName() << " caught " << exc->toString() << std::endl;
  }
  catch (const std::exception & e) {
    std::cerr << getObjName() << " caught exception here: " << e.what() << std::endl; 
  }
  catch (...) {
    std::cerr << getObjName() << " caught unknown exception" << std::endl;
  }
  debugMsg(getObjName() + " terminating.\n");
}

void  SoDa::Thread::sigsegHandler(int sig)
{
  pthread_t tid = pthread_self();
  
  std::cerr << "\n-----------"
	    << "\n-----------"
	    << "\n-----------"
	    << "\n-----------"
	    << " A SoDaThread caught a sig segv "
	    << tid 
	    << "\n-----------"
	    << "\n-----------"
	    << "\n-----------"
	    << "\n-----------"
	    << std::endl;
  // resignal
  signal(sig, SIG_DFL);
  kill(getpid(), SIGSEGV);
}

void SoDa::Thread::hookSigSeg() {
  struct sigaction act;
  sigemptyset(&act.sa_mask);
  act.sa_handler = SoDa::Thread::sigsegHandler;
  act.sa_flags = 0;
  sigaction(SIGSEGV, &act, 0);
}

