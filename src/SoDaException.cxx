/*
  Copyright (c) 2012,2013,2014,2025, 2026 Matthew H. Reilly (kb1vc)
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

#include "SoDaException.hxx"
#include "SoDaBase.hxx"

#include <SoDa/Format.hxx>

namespace SoDa {
  namespace SDR {
    Exception::Exception(const std::string & _reason, 
			 std::shared_ptr<SoDa::Base> obj) :
      std::runtime_error("")
    {
      thrower = obj;
      reason = wrapInTime(_reason);
    }

    Exception::Exception(const char * _reason, 
			 std::shared_ptr<SoDa::Base> obj) :
      std::runtime_error("")
    {
      thrower = obj;
      reason = wrapInTime(std::string(_reason)); 
    }

    /**
     * The constructor
     *
     * @param _reason a SoDa::Format object with an explanation of the error
     * @param obj  a pointer to the SoDa::Base object that triggered the exception (if any).
     */
    Exception::Exception(const SoDa::Format & _reason, 
			 std::shared_ptr<SoDa::Base> obj) : 
      std::runtime_error("")
    {
      thrower = obj;
      reason = wrapInTime(_reason.str()); 
    }

    /**
     * Create a string that explains this exception.
     * @return the exception string
     */
    std::string Exception::toString() const {
      if(thrower != NULL) {
	return SoDa::Format("SoDa Object [%0] threw exception [%1]\n")
	  .addS(thrower->getObjName())
	  .addS(reason)
	  .str();
      }
      else {
	return SoDa::Format("Unknown SoDa Object threw exception [%0]\n")
	  .addS(reason)
	  .str();
      }
    }

    /**
     * Create a string that explains this exception.
     * @return a pointer to a c_str buffer (suitable for generic exception handling.)
     */
    const char * Exception::what() const noexcept {
      return toString().c_str();
    }
    
    std::string Exception::wrapInTime(const std::string & msg) {
      return SoDa::Format("%0 %1")
	.addTD(std::string("%d-%m-%Y %H-$M-$S"),
	      true)
	.addS(msg)
	.str()
	;
    }
  }
}
