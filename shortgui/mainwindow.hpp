/*
Copyright (c) 2017,2025 Matthew H. Reilly (kb1vc)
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

#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QCloseEvent>
#include <QSettings>
#include <QAudioDevice>
#include <QSystemTrayIcon>
// QTimer and QElapsedTimer are used as by-value members of
// MainWindow below, so the full includes are required here.  They
// used to arrive transitively through RadioListener.hpp etc.; now
// that those are forward-declared we must pull the Qt headers in
// explicitly.
#include <QTimer>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QComboBox>
#include <QSlider>
#include <QHash>
#include <functional>

// BandMap stays as a full include because `band_map` is a by-value
// member below -- the compiler needs its size and non-trivial ctor.
#include "BandMap.hpp"

// Everything else in this block is used only via pointer or
// reference in this header, so a forward declaration is enough and
// the full include lives in mainwindow.cpp.  Collapsing these
// headers here means a change in any of them no longer fans out to
// every translation unit that pulls in mainwindow.hpp -- notably the
// gui_common/main_setup_*.cpp files, which otherwise all recompile
// whenever any of these implementation headers moves.
namespace SoDa {
  class GuiParams;
}
namespace GUISoDa {
  class RadioListener;
  class AudioTXServer;
  class HamlibServer;
  class AudioListener;
  class VUMeter;
  class PowerMeter;
}

namespace Ui {
  class MainWindow;
}

class MainWindow : public QMainWindow
{
  Q_OBJECT

public:
  MainWindow(QWidget *parent, SoDa::GuiParams & params);
  ~MainWindow();

public slots:
  /**
   * @brief set the RX frequency label to freq, and
   * send the requested frequency to the SDR radio server. 
   * Update markers in spectrum plots. 
   *
   * This function is called on updates to the RX frequency
   * widget in the GUI or from the hamlib listener process. 
   * 
   * This function will update the TX frequency iff the
   * TX-RX lock switch is set. 
   *
   * @param freq the new RX frequency. 
   */
  void setRXFreq(double freq);

    /**
   * @brief set the TX frequency label to freq, and
   * send the requested frequency to the SDR radio server. 
   * Update markers in spectrum plots. 
   *
   * This function is called on updates to the TX frequency
   * widget in the GUI or from the hamlib listener process. 
   *
   * This function will update the RX frequency iff the
   * TX-RX lock switch is set. 
   *
   * @param freq the new TX frequency. 
   */
  void setTXFreq(double freq);

  void updateBandDisplay(double freq); 

  void changeBand(const QString & band);
  void writeBandMapEntry(bool);
  void fillBandMapEntry(const QString & band);

  /**
   * @brief pop up a notification box and then bail out.
   *
   * @param err_string a descriptive message explaining how we got here. 
   */
  void handleFatalError(const QString & err_string);

  void logContact(bool); 

  void evalNav(const QString & dummy);

  void updateTime(int h, int m, int s);
  void updatePosition(double lat, double lon);

  void restoreSettings();
  void setTXEnabled(bool enabled);
  void saveConfig();
  void saveConfigAs_dlg();
  void restoreConfig_dlg();
  
  void displayAppInfo(bool dummy);
  void displayHelp(bool dummy);

  double getTXRXOffset() const { return tx_rx_offset; }
  bool getFullDuplex() const { return full_duplex; }
  
protected:
  int transmit_intervals; 
  int transmit_seconds; 
  int elapsed_seconds; 
  QElapsedTimer transmit_time; 
  QTimer one_second_timer; 

  QString secondsToElapsed(int seconds); 

  void setupTopControls();
  void setupMidControls();
  void setupLogGPS();

  void setupSettings();
  void setupAudioDeviceList();   
  void setupBandConfig();
  void setupLogEditor();
  
  void setupWaterFall();
  void setupSpectrum();

  void setupHamlib();
  void setupSpectControls();

  // ShortSoDa layout reorganization for 7" touchscreens.
  void reorganizeForShortSoDa();
  void selectTabByName(const QString & name);
  bool isTXCapable() const;
  void showPanelChooser();

  // Indices assigned to each tab after reorganizeForShortSoDa() runs.
  int tab_idx_waterfall   = -1;
  int tab_idx_periodogram = -1;
  int tab_idx_transmit    = -1;
  int tab_idx_settings    = -1;
  int tab_idx_bandconfig  = -1;
  int tab_idx_editlog     = -1;
  int tab_idx_status      = -1;

  // Header bar widgets (shown only on tabs that need them).
  QWidget * qso_info_bar = nullptr;
  QWidget * freq_ctrl_bar = nullptr;

  // Spectrum-panel controls injected in the ShortSoDa layout.
  QComboBox * wf_band_cb    = nullptr;
  QSlider   * wf_af_gain_sl = nullptr;
  QSlider   * wf_rf_gain_sl = nullptr;
  QComboBox * sp_band_cb    = nullptr;
  QSlider   * sp_af_gain_sl = nullptr;
  QSlider   * sp_rf_gain_sl = nullptr;

  void keyPressEvent(QKeyEvent * event) override;
  bool eventFilter(QObject * obj, QEvent * event) override;

  // Alt+key global actions, registered by reorganizeForShortSoDa() so that
  // eventFilter() can dispatch them ahead of any widget that would swallow
  // the key via QEvent::ShortcutOverride.
  QHash<int, std::function<void()>> alt_actions_;

  void widgetSaveRestore(QObject * op, const QString & par, bool save);

  void bandMapSaveRestore(GUISoDa::BandMap & bmap, bool save);
  void saveCurrentFreqs();
  
  void sendCannedCW(const QString & txt);

  void setupStatus();  

  
private:
  // Defined in mainwindow.cpp because the body needs the complete
  // type of radio_listener, which we only forward-declare above.
  void closeEvent(QCloseEvent * event) override;

  QSettings * settings_p;
  bool settings_loaded = false;
  QSystemTrayIcon * tray_icon;

  // Band map
  //   QMap<QString, GUISoDa::Band> band_map;
  GUISoDa::BandMap band_map; 
  
  QString current_band_selector; 
  QString auto_bandswitch_target;

  void setRXFreq_nocross(double freq);
  void setTXFreq_nocross(double freq);   
  
  Ui::MainWindow *ui;

  GUISoDa::RadioListener * radio_listener;

  GUISoDa::AudioListener * audio_listener;

  GUISoDa::AudioTXServer * audio_tx_server;

  GUISoDa::HamlibServer * hlib_server;

  GUISoDa::VUMeter * vu_meter;

  GUISoDa::PowerMeter * power_meter;

  // UI wide state -- this doesn't really fit anywhere else.
  void setTXRXOffset(double v) { tx_rx_offset = v; }
  double tx_rx_offset; 
  bool full_duplex; // if we're in satellite mode... 
};

#endif // MAINWINDOW_H
