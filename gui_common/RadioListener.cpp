/*
Copyright (c) 2017, 2026 Matthew H. Reilly (kb1vc)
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

#include "RadioListener.hpp"
#include <QDebug>
#include <cmath>

namespace GUISoDa {

  RadioListener::RadioListener(QObject * parent, const QString & _socket_basename) : QObject(parent) {
  quit = false;
  socket_basename = _socket_basename;
}

bool RadioListener::init()
{
  tx_gain_min = 0;
  tx_gain_max = 100;
  cmd_socket = new QLocalSocket(this);
  // first wait for the file to be created
  QString cmd_socket_name = socket_basename + "_cmd"; 
  int wcount = 0;
  while(!QFile::exists(cmd_socket_name)) {
    QThread::sleep(5);
    wcount++; 
    if(wcount > 30) {
      qDebug().noquote() << QString("Waited %1 seconds for socket file [%2] to be created.  Is the radio process dead?").arg(wcount * 5).arg(cmd_socket_name);
      emit(fatalError(QString("No socket file [%1] found after timeout of %2 seconds").arg(cmd_socket_name).arg(wcount * 5)));
      return false;       
    }
  }

  cmd_socket->connectToServer(cmd_socket_name); 
  while(!cmd_socket->waitForConnected(30000)) {
    qDebug().noquote() << QString("Waited for connection on local socket [%1_cmd]. Is something wrong?").arg(socket_basename);
    qDebug().noquote() << cmd_socket->errorString();
    QThread::sleep(5); // sleep for 5 seconds...    
  }
    
  connect(cmd_socket, SIGNAL(readyRead()), 
	  this, SLOT(processCmd())); 
  connect(cmd_socket, SIGNAL(errorOccurred(QLocalSocket::LocalSocketError)), 
	  this, SLOT(cmdErrorHandler(QLocalSocket::LocalSocketError)));


  spect_socket = new QLocalSocket(this);
  spect_socket->connectToServer(socket_basename + "_wfall"); 
  while(!spect_socket->waitForConnected(30000)) {
    qDebug().noquote() << QString("Waited 30 seconds for connection on local socket [%1_wfall]. Is something wrong?").arg(socket_basename);
    qDebug().noquote() << cmd_socket->errorString();
    QThread::sleep(5); // sleep for 5 seconds...    
  }
    
  connect(spect_socket, SIGNAL(readyRead()), 
	  this, SLOT(processSpectrum())); 
  connect(spect_socket, SIGNAL(errorOccurred(QLocalSocket::LocalSocketError)), 
	  this, SLOT(cmdErrorHandler(QLocalSocket::LocalSocketError)));

  spect_buffer_len = 0; 

  transverter_lo_freq = 0.0;
  
  return true; 
}

void RadioListener::start()
{
  put(SoDa::Command(SoDa::Command::GET, SoDa::Command::HWMB_REP));
  put(SoDa::Command(SoDa::Command::GET, SoDa::Command::TX_GAIN_RANGE));  
  return; 
}

int RadioListener::put(const char * buf, int len)
{
  cmd_socket->write((char*) &len, sizeof(int)); 

  unsigned int to_go = len; 
  
  const char * cp = buf; 
  while(to_go > 0) {
    int l = cmd_socket->write(cp, to_go); 
    if(l < 0) return l; 
    else {
      to_go -= l; 
      cp += l; 
    }
  }

  cmd_socket->flush();  
  return len; 
}

int RadioListener::get(char * buf, int maxlen)
{
  int len; 
  int stat = cmd_socket->read((char*) & len, sizeof(int));

  if(stat < 0) return stat; 
 
  if(len > maxlen) len = maxlen;

  unsigned int to_go = len; 
  
  char * cp = buf; 
  while(to_go > 0) {
    int l = cmd_socket->read(cp, to_go); 
    if(l < 0) return l; 
    else {
      to_go -= l; 
      cp += l; 
    }
  }

  return len; 
}

bool RadioListener::get(SoDa::Command & cmd)
{
  int len = get((char*) &cmd, sizeof(SoDa::Command));
  return len > 0; 
}

void RadioListener::setupSpectrumBuffer(double cfreq, double span, long buflen)
{
  (void) span;
  // the radio server doesn't know about the transverter.
  // that's up to the GUI to correct - here. 
  spect_center_freq = cfreq - transverter_lo_freq; 

  if(spect_buffer_len < buflen) {
    if(spect_buffer_len > 0) delete[] spect_buffer; 

    spect_buffer_len = buflen; 
    spect_buffer = new float[buflen]; 
  }
  else {
    spect_buffer_len = buflen; 
  }
}

void RadioListener::processSpectrum() {
  
  unsigned int rlen = spect_buffer_len * sizeof(float);
  while(((unsigned int) spect_socket->bytesAvailable()) > (sizeof(int) + rlen)) {
    unsigned int len; 
    spect_socket->read((char*) & len, sizeof(unsigned int));

    if(rlen != len) {
      char * nbuf = new char[len];
      // throw it away. 
      spect_socket->read(nbuf, len); 
      delete[] nbuf; 
    }
    else {
      spect_socket->read((char*) spect_buffer, rlen); 
      emit(updateData(spect_center_freq, spect_buffer)); 
    }
  }
}

void RadioListener::processCmd() {
  SoDa::Command incmd; 
 
  while(((unsigned int) cmd_socket->bytesAvailable()) > sizeof(SoDa::Command)) {
    get(incmd);    
    
    if(incmd.cmd == SoDa::Command::REP) handleREP(incmd);
    else if(incmd.cmd == SoDa::Command::GET) handleGET(incmd);
    else if(incmd.cmd == SoDa::Command::SET) handleSET(incmd);    
  }
}


bool RadioListener::put(const SoDa::Command & cmd, const char * func_name)
{
  int len = put((char*) &cmd, sizeof(SoDa::Command));
  if(len <= 0) {
    perror(QString("Failed to send SET command in function [%1]").arg(func_name).toStdString().c_str());
  }
  return len > 0;
}

void RadioListener::setRXFreq(double freq) {
  // this is where we send the LO corrected frequency (if necessary)
  // we get the LO freq and multiplier from the config band widget
  // Note that the LO is setup for "high side" injection so that
  // tuning works in the right direction.
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RX_TUNE_FREQ, freq + transverter_lo_freq), __PRETTY_FUNCTION__);

  current_rx_freq = freq;
}

void RadioListener::setTXFreq(double freq) {
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::TX_TUNE_FREQ, freq + transverter_lo_freq), __PRETTY_FUNCTION__);

  current_tx_freq = freq; 
}

void RadioListener::setRXGain(int gain) {
  double dgain = gain;   
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RX_RF_GAIN, dgain), __PRETTY_FUNCTION__);
}

void RadioListener::setTXGain(int gain) {
  // gain is relative to max -- so we subtract from max gain.  
  double dgain = ((double) gain);  
  
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::TX_RF_GAIN, dgain), __PRETTY_FUNCTION__);
}

void RadioListener::setAFGain(int gain) {
  if (gain <= 0) gain = 1;  // prevent log10(0) → -inf
  // Map slider 1..100 → dgain 0..60.5.
  // BaseBandRX converts dgain via af_gain = 10^(0.25*(dgain-50)).
  // At slider=100: dgain=60.5 → af_gain≈316 (+50 dB).
  // At slider=49:  dgain≈50  → af_gain=1.0 (unity).
  double dgain = 60.5 * (log10((double)gain) / log10(100.0));
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RX_AF_GAIN, dgain), __PRETTY_FUNCTION__);
}

void RadioListener::setTXAFGain(int gain) {
  // Slider 0..100 with unity at 50.  Server applies gain = 10^(0.1*(dparms[0]-50)).
  // Square-law taper: fine control near unity, endpoints still reach ±50 dB.
  //   slider=50 → 0 dB, slider=60 → +2 dB, slider=75 → +12.5 dB, slider=100 → +50 dB.
  double x = (double)gain - 50.0;
  double dgain = 50.0 + (x * std::fabs(x)) / 50.0;
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::TX_AF_GAIN, dgain), __PRETTY_FUNCTION__);
}

void RadioListener::setAFSidetoneGain(int gain) {
  double dgain = gain;   
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RX_AF_SIDETONE_GAIN, dgain), __PRETTY_FUNCTION__);
}

void RadioListener::setTransverterLO(double freq) {
  transverter_lo_freq = freq;
}


void RadioListener::setModulation(int mod_id)
{

  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RX_MODE, mod_id), __PRETTY_FUNCTION__);
  
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::TX_MODE, mod_id), __PRETTY_FUNCTION__);
}

void RadioListener::setAFFilter(int id)
{
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RX_AF_FILTER, id), __PRETTY_FUNCTION__);
}

bool RadioListener::handleREP(const SoDa::Command & cmd) 
{
  switch(cmd.target) {
  case SoDa::Command::MOD_SEL_ENTRY:
    emit(addModulation(QString(cmd.sparm), cmd.tag));
    break; 
  case SoDa::Command::AF_FILT_ENTRY:
    emit(addFilterName(QString(cmd.sparm), cmd.tag));
    break; 
  case SoDa::Command::RX_ANT_NAME:
    emit(addRXAntName(QString(cmd.sparm)));
    break; 
  case SoDa::Command::TX_ANT_NAME:
    emit(addTXAntName(QString(cmd.sparm)));
    break;
  case SoDa::Command::SPEC_DIMS: // 1 1 neither works 0 0 wfall works 0 1 neither works 1 0 both work (!)
    emit(configureSpectrum(cmd.dparms[0] - 1.0 * transverter_lo_freq, cmd.dparms[1], ((long) cmd.dparms[2])));
    setupSpectrumBuffer(cmd.dparms[0] - 0.0 * transverter_lo_freq, cmd.dparms[1], (long) cmd.dparms[2]);
    break; 
  case SoDa::Command::HWMB_REP:
    emit(repHWMBVersion(QString(cmd.sparm)));
    break; 
  case SoDa::Command::SDR_VERSION:
    emit(repSDRVersion(QString(cmd.sparm)));
    break; 
  case SoDa::Command::RX_AF_FILTER_SHAPE:
    emit(repMarkerOffset(cmd.dparms[0], cmd.dparms[1])); 
    break; 
  case SoDa::Command::INIT_SETUP_COMPLETE:
    emit(initSetupComplete());
    break;
  case SoDa::Command::TX_STATE:
    emit(repPTT(cmd.iparms[0] >= SoDa::Command::TX_ON_0));
    break;
  case SoDa::Command::TX_ENV_POW:
    emit(repTXEnvPower(cmd.dparms[0]));
    break;
  case SoDa::Command::TX_GAIN_RANGE:
    emit(repGainRange(cmd.dparms[0], cmd.dparms[1])); 
    tx_gain_min = cmd.dparms[0]; 
    tx_gain_max = cmd.dparms[1]; 
    break;
  default:
    break; 
  }
  return true; 
}

void RadioListener::setRXAnt(const QString & antname)
{
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RX_ANT, antname.toStdString()), __PRETTY_FUNCTION__);
}

void RadioListener::setTXAnt(const QString & antname)
{
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::TX_ANT, antname.toStdString()), __PRETTY_FUNCTION__);
}

void RadioListener::setSpectrumCenter(double freq) 
{
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::SPEC_CENTER_FREQ, freq + transverter_lo_freq), __PRETTY_FUNCTION__);
}

void RadioListener::setSpectrumUpdateRate(int rate)
{
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::SPEC_UPDATE_RATE, rate), __PRETTY_FUNCTION__);
}  

void RadioListener::setSpectrumAvgWindow(int window)
{
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::SPEC_AVG_WINDOW, window), __PRETTY_FUNCTION__);
}

void RadioListener::setCWSpeed(int speed)
{
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::TX_CW_SPEED, speed), __PRETTY_FUNCTION__);
}

void RadioListener::setSidetoneVolume(int vol)
{
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RX_AF_SIDETONE_GAIN, ((double) vol)), __PRETTY_FUNCTION__);
}

void RadioListener::setSquelchLevel(int lev) 
{
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::NBFM_SQUELCH, ((double) lev)), __PRETTY_FUNCTION__);
}

void RadioListener::setClockRef(int external)
{
  int clock_source = (external != Qt::Unchecked) ? SoDa::Command::EXTERNAL : SoDa::Command::INTERNAL;
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::CLOCK_SOURCE, clock_source), __PRETTY_FUNCTION__);
}

void RadioListener::setPTT(bool on, bool full_duplex)
{
  int tx_state = on ? SoDa::Command::TX_ON_0 : SoDa::Command::TX_OFF_0;
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::TX_STATE, tx_state, full_duplex), __PRETTY_FUNCTION__);
}

void RadioListener::setRecordDirectory(const QString & dir)
{
  rf_record_dir = dir;
  // Push now so the server reflects the GUI's current pick as early
  // as possible.  This may be a no-op at startup if MainWindow calls
  // us before radio_listener->init() has connected the UDS; that's
  // why recordRF() also calls sendRecordDirectory() just before each
  // RF_RECORD_START (belt-and-suspenders).
  sendRecordDirectory();
}

void RadioListener::sendRecordDirectory()
{
  // sparm is a 64-byte buffer including the NUL that the Command
  // string ctor writes, so each chunk carries at most 63 UTF-8 bytes.
  // First RF_RECORD_DIR_CLEAR, then one RF_RECORD_DIR_APPEND per
  // chunk.  Server side (IFRecorder::execSetCommand) stitches the
  // chunks back together into record_dir.
  //
  // Two separate targets (rather than one target with an in-band
  // clear/append discriminator) is deliberate: iparms, dparms, and
  // sparm share storage in Command via a union (Command.hxx:818),
  // so any attempt to carry a flag in iparms[0] would corrupt the
  // first four bytes of sparm.
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RF_RECORD_DIR_CLEAR),
      __PRETTY_FUNCTION__);
  QByteArray dir_bytes = rf_record_dir.toUtf8();
  const int kChunkMax = 63;
  for(int i = 0; i < dir_bytes.size(); i += kChunkMax) {
    QByteArray chunk = dir_bytes.mid(i, kChunkMax);
    put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RF_RECORD_DIR_APPEND,
                      chunk.constData()),
        __PRETTY_FUNCTION__);
  }
}

void RadioListener::recordRF(int checkbox_state)
{
  if(checkbox_state == Qt::Checked) {
    // Re-push the directory just before starting so the server picks
    // up the current GUI-side value even if the startup push landed
    // before the UDS was connected.  Cheap; rigctld-level overhead.
    sendRecordDirectory();
    QString fname = QString("SoDaRF_%1.cf").arg(QDateTime::currentDateTime().toString("dd_MM_yy_HH_MM_ss"));
    put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RF_RECORD_START, fname.toStdString()), __PRETTY_FUNCTION__);
  }
  else if(checkbox_state == Qt::Unchecked) {
    put(SoDa::Command(SoDa::Command::SET, SoDa::Command::RF_RECORD_STOP), __PRETTY_FUNCTION__);
  }
}

void RadioListener::setCarrier(bool on)
{
  int carrier_state = on ? 1 : 0;
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::TX_BEACON, carrier_state), __PRETTY_FUNCTION__);
}

void RadioListener::clearCWBuffer()
{
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::TX_CW_FLUSHTEXT), __PRETTY_FUNCTION__);
}

void RadioListener::sendCW(const QString & txt)
{
  char cwbuf[SoDa::Command::getMaxStringLen()]; 
  int i, j; 
  for(i = 0, j = 0; i <= txt.size(); i++) {
    if(i == txt.size()) {
      cwbuf[j] = '\000';
    }
    else {
      char c = txt.at(i).toLatin1();
      if(isprint(c)) {
	cwbuf[j] = c; 
      }
      else {
	cwbuf[j] = ' '; 
      }
    }

    j++; 

    if((j >= SoDa::Command::getMaxStringLen()) || (i == txt.size())) {
      put(SoDa::Command(SoDa::Command::SET, SoDa::Command::TX_CW_TEXT, cwbuf), __PRETTY_FUNCTION__);
      j = 0; 
    }
  }
}

bool RadioListener::handleSET(const SoDa::Command & cmd)
{
  switch(cmd.target) {
  default:
    break; 
  }
  
  return true; 
}

bool RadioListener::handleGET(const SoDa::Command & cmd)
{
  switch(cmd.target) {
  default:
    break; 
  }
  return true; 
}

void RadioListener::closeRadio()
{
  put(SoDa::Command(SoDa::Command::SET, SoDa::Command::STOP, 0), __PRETTY_FUNCTION__);
}

}
