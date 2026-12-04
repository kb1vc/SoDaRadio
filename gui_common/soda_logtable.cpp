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

#include "soda_logtable.hpp"
#include <iostream>
#include <QFile>
#include <QMessageBox>
#include <QXmlStreamWriter>
#include <QXmlStreamReader>
#include <QDebug>
#include <QDateTime>

#include <SoDa/Format.hxx>

GUISoDa::LogTable::LogTable(QWidget *parent) :
  QTableWidget(parent)
{
  horizontalHeader()->setStretchLastSection(true);

  QStringList headers;
  headers << "Date" << "Time" << "From Call" << "From Grid" << "To Call" << "To Grid"
	  << "Mode" << "RX Freq" << "TX Freq" << "Comment";
  setColumnCount(headers.size());  
  
  setKeys(headers);

  setShowGrid(true);


  connect(this, &GUISoDa::LogTable::cellChanged,
	  [this](int row, int col) {
	    QTableWidgetItem * itm = this->item(row, col);
	    if (itm) emit entryUpdated(row, this->current_headers.at(col), itm->text()); });

  connect(this, SIGNAL(cellChanged(int, int)),
	  this, SLOT(recordChange(int, int)));

  next_used_row = 0; 
  
  // open a default log file in the current working dir as 
  // SoDa_DDMMYY_HHMMSS.soda_log
  QDateTime utc_time(QDateTime::currentDateTime().toUTC());

  QString logfname = QString("SoDa_%1_%2.soda_log").arg(utc_time.toString("ddMMyy")).arg(utc_time.toString("hhmmss"));
  log_file_out = NULL; 
  setLogFile(logfname); 
}

void GUISoDa::LogTable::setKeys(QStringList headers)
{
  current_headers = headers; // save the header list -- they'll be used for keys.
  setHorizontalHeaderLabels(headers);
}

GUISoDa::LogTable::~LogTable()
{
  // write the log report
  // close the log file.
  if(log_file_out != NULL) {
    int logsize = log_file_out->size();    
    if(logsize == 0) {
      log_file_out->remove();
    }
    else {
      log_file_out->close();    
    }
  }
}

bool GUISoDa::LogTable::emptyRow(int r) {
  for(int i = 0; i < columnCount(); i++) {
    if(item(r, i)) return false; 
  }
  return true; 
}

void GUISoDa::LogTable::writeLogReport(const QString & fname)
{
  int rows = rowCount();
  int cols = columnCount();

  setLogFile(fname); 
  
  // we're going to write row,col,value streams to the output
  QTextStream out(log_file_out);
  for(int i = 0; i < rows; i++) {

    if(emptyRow(i)) continue; 

    for(int j = 0; j < cols; j++) {
      QTableWidgetItem * itm(item(i,j));
      if(itm) {
	out << QString("%1:%2:%3\n").arg(i).arg(j).arg(itm->text());
      }
    }
  }
  log_file_out->flush();
}

void GUISoDa::LogTable::recordChange(int r, int c)
{
  if((log_file_out != NULL) && log_file_out->isOpen()) {
    QTableWidgetItem * itm(item(r, c));
    QString line = itm
      ? QString("%1:%2:%3\n").arg(r).arg(c).arg(itm->text())
      : QString("%1:%2: \n").arg(r).arg(c);
    log_file_out->write(line.toUtf8());
    log_file_out->flush();
  }
}


void GUISoDa::LogTable::readLogReport(const QString & fname)
{
  // Loads a `.soda_log` file written by writeLogReport.  Format is one
  // record per line: `<row>:<col>:<text>`.  Users can hand this file
  // around, so the parser treats its input as untrusted -- a malformed
  // or deliberately crafted file must not OOM, hang, or crash the GUI.
  //
  // Caps:
  //  * kMaxLines bounds total work per load.  A legitimate ham-radio
  //    contact log of this age shouldn't come close.
  //  * kMaxRow bounds the absolute row index we're willing to grow the
  //    table to.  Each row costs ~hundreds of bytes in Qt, so an
  //    uncapped parser faced with "9999999999:0:x" times N lines could
  //    push GUI memory into the GB range.
  static constexpr int kMaxLines = 100000;
  static constexpr int kMaxRow   = 1000000;

  qDebug().noquote() << QString("Reading log file [%1]").arg(fname);
  QFile infile(fname);

  if(!infile.open(QFile::ReadOnly)) {
    QMessageBox::information(this, tr("Unable to open file for reading"),
			     infile.errorString());
    return;
  }

  QString lbuf;
  QTextStream instr(&infile);
  int row_start = next_used_row;
  int max_row = -1;
  int line_num = 0;
  int bad_lines = 0;
  bool truncated = false;
  const int col_count = columnCount();

  while(!(lbuf = instr.readLine()).isNull()) {
    if(++line_num > kMaxLines) {
      truncated = true;
      break;
    }

    // Find the two colon separators.  indexOf() returns -1 on miss;
    // the old code fed -1 straight into mid() and toInt() with
    // confusing results (entire line parsed as row, col defaulted to
    // 0 silently), so reject up front.
    int co0 = lbuf.indexOf(':');
    int co1 = (co0 >= 0) ? lbuf.indexOf(':', co0 + 1) : -1;
    if(co0 < 0 || co1 < 0) {
      ++bad_lines;
      continue;
    }

    // QString::toInt(&ok) tells us whether the field actually parsed;
    // the old code used the no-ok overload which returns 0 on failure
    // and gives garbage input the same interpretation as "0:0:...".
    bool row_ok = false, col_ok = false;
    int parsed_row = lbuf.mid(0, co0).toInt(&row_ok);
    int parsed_col = lbuf.mid(co0 + 1, co1 - (co0 + 1)).toInt(&col_ok);
    if(!row_ok || !col_ok) {
      ++bad_lines;
      continue;
    }

    if(parsed_row < 0 || parsed_col < 0 || parsed_col >= col_count) {
      ++bad_lines;
      continue;
    }

    // Do the row offset arithmetic in 64 bits to avoid signed overflow
    // when row_start has been bumped up by prior loads.
    qint64 abs_row_64 = static_cast<qint64>(parsed_row) + row_start;
    if(abs_row_64 < 0 || abs_row_64 > kMaxRow) {
      ++bad_lines;
      continue;
    }
    int row = static_cast<int>(abs_row_64);
    int col = parsed_col;

    QString val = lbuf.mid(co1 + 1);
    if((row + 10) > rowCount()) setRowCount(rowCount() + 20);
    setItem(row, col, new QTableWidgetItem(val));
    if(row > max_row) max_row = row;
  }

  // Only advance next_used_row if we actually placed any rows -- a file
  // consisting entirely of bad lines shouldn't shift the baseline.
  if(max_row >= 0) {
    next_used_row = max_row + 1;
  }
  infile.close();

  if(truncated || bad_lines > 0) {
    QString msg;
    if(truncated) {
      msg = tr("Log file [%1] exceeded the %2-line cap and was truncated.")
              .arg(fname).arg(kMaxLines);
      if(bad_lines > 0) msg += QString("\n");
    }
    if(bad_lines > 0) {
      msg += tr("Skipped %1 malformed line(s) in [%2].")
               .arg(bad_lines).arg(fname);
    }
    QMessageBox::warning(this, tr("Log file had problems"), msg);
  }
}

void GUISoDa::LogTable::readLogReportDlg()
{
  QString fname = QFileDialog::getOpenFileName(this, 
					       tr("Read Log Report from File"), 
					       "", 
					       tr("*.soda_log (*.soda_log);;All Files(*)"));
  if(!fname.isEmpty()) readLogReport(fname);
}

void GUISoDa::LogTable::writeLogReportDlg()
{
  QString fname = QFileDialog::getSaveFileName(this, 
					       tr("Write Log Report to File"), 
					       "", 
					       tr("*.soda_log (*.soda_log);;All Files(*)"));
  if(!fname.isEmpty()) writeLogReport(fname);
}


void GUISoDa::LogTable::logContact(const QString & from_call,
			  const QString & from_grid,
			  const QString & to_call,
			  const QString & to_grid,
			  const QString & mode,		  
			  const QString & comment,
			  double rx_freq,
			  double tx_freq)
{
  QDateTime utc_time(QDateTime::currentDateTime().toUTC());

  // Expand the table before writing — setItem() silently drops writes to
  // rows that don't exist yet.
  if (next_used_row >= rowCount()) {
    setRowCount(next_used_row + 20);
  }

  setField(next_used_row, "Date", utc_time.toString("d-MMM-yyyy"));
  setField(next_used_row, "Time", utc_time.toString("hh:mm:ss"));
  setField(next_used_row, "From Call", from_call);
  setField(next_used_row, "From Grid", from_grid);
  setField(next_used_row, "To Call", to_call);
  setField(next_used_row, "To Grid", to_grid);
  setField(next_used_row, "Mode", mode);
  setField(next_used_row, "Comment", comment);
  auto rxf_str = SoDa::Format("%0").addI((int) rx_freq, 9, ',').str();
  auto txf_str = SoDa::Format("%0").addI((int) tx_freq, 9, ',').str();  
  setField(next_used_row, "RX Freq", QString::fromStdString(rxf_str));
  setField(next_used_row, "TX Freq", QString::fromStdString(txf_str));
  // scroll so the edit log window shows the last entry
  scrollToItem(item(next_used_row, 1));

  next_used_row++;
}

void GUISoDa::LogTable::setLogFile(const QString & fname)
{
  if(log_file_out != NULL) {
    log_file_out->close();
  }

  log_file_out = new QFile(fname); 
  if(!log_file_out->open(QIODevice::WriteOnly)) {
    QMessageBox::information(this, tr("Unable to open file for writing"),
			     log_file_out->errorString());
    return; 
  }
}
