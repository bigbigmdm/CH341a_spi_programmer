/*
 * Copyright (C) 2023 Mikhail Medvedev <e-ink-reader@yandex.ru>
 *
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */
#include "mainwindow.h"
#include "ui_mainwindow.h"
#include <QLineEdit>
#include <QLabel>
#include <QMessageBox>
#include <QErrorMessage>
#include <QDragEnterEvent>
#include <QtGui>
#include <QElapsedTimer>
#include <QThread>
#include <cstring>
#include <utility>
#include "qhexedit.h"
#include "dialogsp.h"
#include "dialogrp.h"
#include <alloca.h>

namespace {
enum FlashStep : unsigned { Detect = 1, Read = 2, Erase = 4, Write = 8, Verify = 16 };

// The C driver has a process-global USB handle. Only one job may own it.
class FlashJob final : public QThread
{
public:
    using QThread::QThread;

    unsigned steps;
    int size, page, speed;
    QProgressBar *progress;
    QByteArray data;
    QString error;
    int connection = -1;
    JEDEC id{};

private:
    void run() override
    {
        connection = ch341Configure(CH341A_USB_VENDOR, CH341A_USB_PRODUCT);
        if (connection != 0) {
            error = tr("Cannot open the CH341A programmer. Check its connection and USB permissions.");
            return;
        }
        struct Release {
            ~Release() { ch341Release(); }
        } release;
        if (ch341SetStream(speed) != 3) {
            error = tr("Cannot configure the programmer.");
            return;
        }
        if (steps == Detect) {
            id = GetJedecId();
            if ((id.man == 0xff && id.type == 0xff && id.capacity == 0xff) ||
                (id.man == 0 && id.type == 0 && id.capacity == 0)) {
                error = tr("No flash chip detected.");
            }
            return;
        }

        int completed = 0;
        QElapsedTimer progressTimer;
        progressTimer.start();
        const auto reportProgress = [this, &completed, &progressTimer](bool force) {
            ++completed;
            if (force || progressTimer.elapsed() >= 50) {
                QMetaObject::invokeMethod(progress, "setValue", Qt::QueuedConnection,
                                          Q_ARG(int, completed));
                progressTimer.restart();
            }
        };
        if (steps & Erase) {
            if (ch341EraseChip() != 0) {
                error = tr("Could not start chip erase.");
                return;
            }
            QElapsedTimer eraseTimer;
            eraseTimer.start();
            while (true) {
                const int status = ch341ReadStatus();
                if (status < 0 || eraseTimer.elapsed() >= 120000) {
                    error = status < 0 ? tr("Could not read erase status.") : tr("Chip erase timed out.");
                    return;
                }
                if (!(status & 1))
                    break;
                msleep(100);
            }
            reportProgress(true);
        }

        if (steps & Read)
            data.resize(size);
        auto *bytes = reinterpret_cast<uint8_t *>(data.data());
        QByteArray scratch;
        if (steps & Verify)
            scratch.resize(page);
        auto *readback = reinterpret_cast<uint8_t *>(scratch.data());
        for (const FlashStep step : {Read, Write, Verify}) {
            if (!(steps & step))
                continue;
            for (int offset = 0; offset < size; offset += page) {
                auto *block = bytes + offset;
                if (step == Write) {
                    if (ch341SpiWrite(block, offset, page) != 0) {
                        error = tr("Write failed at 0x%1. The chip may be partially programmed.").arg(offset, 0, 16);
                        return;
                    }
                } else {
                    if (ch341SpiRead(step == Verify ? readback : block, offset, page) != 3) {
                        error = tr("Read failed at 0x%1.").arg(offset, 0, 16);
                        return;
                    }
                    if (step == Verify && std::memcmp(block, readback, page) != 0) {
                        int i = 0;
                        while (block[i] == readback[i])
                            ++i;
                        error = tr("Verification failed at 0x%1: expected %2, read %3.")
                                    .arg(offset + i, 0, 16)
                                    .arg(block[i], 2, 16, QLatin1Char('0'))
                                    .arg(readback[i], 2, 16, QLatin1Char('0'));
                        return;
                    }
                }
                reportProgress(offset + page == size);
            }
        }
    }
};
}

MainWindow::MainWindow(QWidget *parent) :
    QMainWindow(parent),
    ui(new Ui::MainWindow)
{
    int index2;
    max_rec = 0;
    ui->setupUi(this);
    ui->statusBar->addPermanentWidget(ui->lStatus,0);
    ui->statusBar->addPermanentWidget(ui->eStatus,0);
    ui->statusBar->addPermanentWidget(ui->jLabel,0);
    ui->statusBar->addPermanentWidget(ui->jedecEdit,0);
    ui->progressBar->setValue(0);
    ui->comboBox_name->addItems({""});
    ui->comboBox_man->addItems({""});
    ui->comboBox_vcc->addItems({ " ", "3.3 V", "1.8 V", "5.0 V"});
    //0 = 20kHz; 1 = 100kHz, 2 = 400kHz, 3 = 750kHz
    //ui->comboBox_speed->addItem(" ", -1); //uncorrected value
    ui->comboBox_speed->addItem("750 khz", 3);
    ui->comboBox_speed->addItem("400 khz", 2);
    ui->comboBox_speed->addItem("100 khz", 1);
    ui->comboBox_speed->addItem("20 khz", 0);

    ui->comboBox_page->addItem(" ", 0);
    ui->comboBox_page->addItem("1", 1);
    ui->comboBox_page->addItem("2", 2);
    ui->comboBox_page->addItem("4", 4);
    ui->comboBox_page->addItem("8", 8);
    ui->comboBox_page->addItem("16", 16);
    ui->comboBox_page->addItem("32", 32);
    ui->comboBox_page->addItem("64", 64);
    ui->comboBox_page->addItem("128", 128);
    ui->comboBox_page->addItem("256", 256);
    ui->comboBox_page->addItem("512", 512);

    ui->comboBox_size->addItem(" ", 0);
    ui->comboBox_size->addItem("64 K", 64 * 1024);
    ui->comboBox_size->addItem("128 K", 128 * 1024);
    ui->comboBox_size->addItem("256 K", 256 * 1024);
    ui->comboBox_size->addItem("512 K", 512 * 1024);
    ui->comboBox_size->addItem("1 M", 1024 * 1024);
    ui->comboBox_size->addItem("2 M", 2048 * 1024);
    ui->comboBox_size->addItem("4 M", 4096 * 1024);
    ui->comboBox_size->addItem("8 M", 8192 * 1024);
    ui->comboBox_size->addItem("16 M", 16384 * 1024);
    ui->comboBox_size->addItem("32 M", 32768 * 1024);
    ui->comboBox_size->addItem("64 M", 65536 * 1024);
    currentSpeed = 0;
    blockStartAddr = 0;
    blockLen = 0;
    // connect and status check
    statusCH341 = ch341Configure(0x1a86,0x5512); // VID 1a86 PID 5512 for CH341A
    ch341StatusFlashing();
    chipData.resize(256);
    for (int i=0; i < 256; i++)
    {
        chipData[i] = char(0xff);
    }

    //ch341SetStream(3);
    ch341Release();
    hexEdit = new QHexEdit(ui->frame);
    hexEdit->setGeometry(0,0,ui->frame->width(),ui->frame->height());
     hexEdit->setData(chipData);
    //ui->pushButton->resize(165, ui->pushButton->height()); //change height // widget->setFixedWidth(165)
    //opening chip database file
    ui->statusBar->showMessage("Opening DAT file");
    QFile datfile("CH341a.Dat");
    QByteArray dataChips;
    if (!datfile.open(QIODevice::ReadOnly))
    {
        QMessageBox::about(this, "Error", "Error loading chip database file!");
        return;
    }
    dataChips = datfile.readAll();
    datfile.close();
    //parsing dat file
    ui->statusBar->showMessage("Parsing DAT file");
    //parsing qbytearray
    char txtBuf[0x30];
    int i, j, recNo, dataPoz, dataSize, delay;
    uint32_t chipSize;
    uint16_t blockSize;
    unsigned char tmpBuf;
    dataPoz = 0;
    recNo = 0;
    QStringList verticalHeader;
    dataSize = dataChips.length();
    while (dataPoz < dataSize)
    {
        for (j=0; j<0x30; j++)
             {
                 txtBuf[j] = 0;
             }
        j = 0;
             while ((j < 0x10) && (dataChips[recNo * 0x44 + j] != ',')) // ASCII data reading
             {
                 txtBuf[j] = dataChips[recNo * 0x44 + j];
                 j++;
             }
             if (txtBuf[1] == 0x00) break;
             chips[recNo].chipTypeTxt = QByteArray::fromRawData(txtBuf, 0x30);
         for (i=0; i<0x30; i++)
             {
                 txtBuf[i] = 0;
             }
         j++;
         i = 0;
         while ((i < 0x20) && (dataChips[recNo * 0x44 + j] != ',')) // ASCII data reading
         {
             txtBuf[i] = dataChips[recNo * 0x44 + j];
             j++;
             i++;
         }
             chips[recNo].chipManuf = QByteArray::fromRawData(txtBuf, 0x30);
             for (i=0; i<0x30; i++)
                 {
                     txtBuf[i] = 0;
                 }
             j++;
             i = 0;
             while ((i < 0x30) && (dataChips[recNo * 0x44 + j] != '\0')) // ASCII data reading
             {
                 txtBuf[i] = dataChips[recNo * 0x44 + j];
                 j++;
                 i++;
             }
             chips[recNo].chipName = QByteArray::fromRawData(txtBuf, 0x30);            
             chips[recNo].chipJedecIDMan = static_cast<uint8_t>(dataChips[recNo * 0x44 + 0x32]);
             chips[recNo].chipJedecIDDev = static_cast<uint8_t>(dataChips[recNo * 0x44 + 0x31]);
             chips[recNo].chipJedecIDCap = static_cast<uint8_t>(dataChips[recNo * 0x44 + 0x30]);
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x34]);
             chipSize = tmpBuf;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x35]);
             chipSize = chipSize + tmpBuf * 256;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x36]);
             chipSize = chipSize + tmpBuf * 256 * 256;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x37]);
             chipSize = chipSize + tmpBuf * 256 * 256 * 256;
             chips[recNo].chipSize = chipSize;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x38]);
             blockSize = tmpBuf;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x39]);
             blockSize = blockSize + tmpBuf * 256;
             chips[recNo].blockSize = blockSize;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x3a]);
             chips[recNo].chipTypeHex = tmpBuf;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x3b]);
             chips[recNo].algorithmCode = tmpBuf;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x3c]);
             delay = tmpBuf;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x3d]);
             delay = delay + tmpBuf * 256;
             chips[recNo].delay = delay;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x3e]);
             chips[recNo].extend = tmpBuf;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x40]);
             chips[recNo].eeprom = tmpBuf;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x42]);
             chips[recNo].eepromPages = tmpBuf;
             tmpBuf = static_cast<unsigned char>(dataChips[recNo * 0x44 + 0x43]);
             if (tmpBuf == 0x00) chips[recNo].chipVCC = "3.3 V";
             if (tmpBuf == 0x01) chips[recNo].chipVCC = "1.8 V";
             if (tmpBuf == 0x02) chips[recNo].chipVCC = "5.0 V";
             dataPoz = dataPoz + 0x44; //next record
             verticalHeader.append(QString::number(recNo));
             recNo++;
    }
    max_rec = recNo;
    for (i = 0; i<max_rec; i++)
    {
        //replacing items to combobox Manufacture
        index2 = ui->comboBox_man->findText(chips[i].chipManuf);
                    if ( index2 == -1 ) ui->comboBox_man->addItem(chips[i].chipManuf);
    }
     ui->comboBox_man->setCurrentIndex(0);
     ui->statusBar->showMessage("");

}

MainWindow::~MainWindow()
{
    if (flashJob)
        flashJob->wait();
    delete ui;
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (flashJob) {
        ui->statusBar->showMessage(tr("Wait for the flash operation to finish before closing."));
        event->ignore();
        return;
    }
    QMainWindow::closeEvent(event);
}

void MainWindow::startFlashJob(unsigned steps)
{
    if (!steps || flashJob)
        return;

    const int size = ui->comboBox_size->currentData().toInt();
    const int page = ui->comboBox_page->currentData().toInt();
    const int passes = bool(steps & Read) + bool(steps & Write) + bool(steps & Verify);
    if (passes && (size <= 0 || page <= 0 || size % page)) {
        QMessageBox::warning(this, tr("Error"), tr("Detect the chip or select its size and page size first."));
        return;
    }
    QByteArray data;
    if (steps & (Write | Verify)) {
        data = hexEdit->data();
        if (data.size() != size) {
            QMessageBox::warning(this, tr("Error"),
                                 tr("Load a %1-byte image before programming or verifying this chip.").arg(size));
            return;
        }
    }

    auto *job = new FlashJob(this);
    job->steps = steps;
    job->size = size;
    job->page = page;
    job->speed = currentSpeed;
    job->progress = ui->progressBar;
    job->data = std::move(data);
    flashJob = job;

    const auto setControlsEnabled = [this](bool enabled) {
        ui->groupBox->setEnabled(enabled);
        ui->groupBox_2->setEnabled(enabled);
        ui->mainToolBar->setEnabled(enabled);
        ui->menuBar->setEnabled(enabled);
        hexEdit->setEnabled(enabled);
    };
    setControlsEnabled(false);
    ui->progressBar->setRange(0, (passes ? passes * (size / page) : 0) + bool(steps & Erase));
    ui->progressBar->setValue(0);
    ui->statusBar->showMessage(steps == Detect ? tr("Detecting flash…") :
                              steps == Read ? tr("Reading flash…") :
                              steps == Erase ? tr("Erasing flash…") :
                              steps == Verify ? tr("Verifying flash…") : tr("Programming flash…"));

    connect(job, &QThread::finished, this, [this, job, setControlsEnabled] {
        flashJob = nullptr;
        statusCH341 = job->connection;
        ch341StatusFlashing();
        if (job->error.isEmpty()) {
            if (job->steps == Detect)
                updateDetectedChip(job->id);
            else if (job->steps == Read) {
                chipData = std::move(job->data);
                hexEdit->setData(chipData);
            }
        }
        ui->progressBar->setRange(0, 100);
        ui->progressBar->setValue(job->error.isEmpty() ? 100 : 0);
        ui->statusBar->showMessage(job->error.isEmpty() ? tr("Operation complete.") : tr("Operation failed."));
        setControlsEnabled(true);
        const QString error = job->error;
        job->deleteLater();
        if (!error.isEmpty())
            QMessageBox::warning(this, tr("Error"), error);
    }, Qt::QueuedConnection);
    job->start();
}

void MainWindow::updateDetectedChip(JEDEC id)
{
    ui->jedecEdit->setText(bytePrint(id.man) + " " + bytePrint(id.type) + " " + bytePrint(id.capacity));
    const auto select = [](QComboBox *box, int index) {
        if (index >= 0)
            box->setCurrentIndex(index);
    };
    for (int i = 0; i < max_rec; ++i) {
        const auto &chip = chips[i];
        if (id.man != chip.chipJedecIDMan || id.type != chip.chipJedecIDDev ||
            id.capacity != chip.chipJedecIDCap)
            continue;
        select(ui->comboBox_man, ui->comboBox_man->findText(chip.chipManuf));
        select(ui->comboBox_name, ui->comboBox_name->findText(chip.chipName));
        select(ui->comboBox_size, ui->comboBox_size->findData(chip.chipSize));
        select(ui->comboBox_page, ui->comboBox_page->findData(chip.blockSize));
        select(ui->comboBox_vcc, ui->comboBox_vcc->findText(chip.chipVCC));
        break;
    }
}
QString MainWindow::bytePrint(unsigned char z)
{
    unsigned char s;
    s = z / 16;
    if (s > 0x9) s = s + 0x37;
    else s = s + 0x30;
    z = z % 16;
    if (z > 0x9) z = z + 0x37;
    else z = z + 0x30;
    return QString(s) + QString(z);
}

void MainWindow::on_pushButton_clicked()
{
    startFlashJob(Read);
}
QString MainWindow::sizeConvert(int a)
{
    QString rez;
    rez = "0";
    if (a < 1024) rez = QString::number(a) + " B";
    else if ((a < 1024 * 1024)) rez = QString::number(a/1024) + " K";
    else rez = QString::number(a/1024/1024) + " M";
    return rez;
}

void MainWindow::on_pushButton_2_clicked()
{
    startFlashJob(Detect);
}

void MainWindow::on_comboBox_size_currentIndexChanged(int)
{
    const int size = ui->comboBox_size->currentData().toInt();
    if (size > 0 && ui->comboBox_page->currentData().toInt() > 0) {
        chipData.fill(char(0xff), size);
        hexEdit->setData(chipData);
    }
}

void MainWindow::on_comboBox_page_currentIndexChanged(int index)
{
    on_comboBox_size_currentIndexChanged(index);
}

void MainWindow::on_comboBox_speed_currentIndexChanged(int index)
{
    if (ui->comboBox_speed->currentData().toInt() != -1)
    {
       currentSpeed =  static_cast<unsigned char>(ui->comboBox_speed->currentData().toInt());
    }
    index = index + 0;
}

void MainWindow::on_actionDetect_triggered()
{
   MainWindow::on_pushButton_2_clicked();
}

void MainWindow::on_actionSave_triggered()
{

    ui->statusBar->showMessage("Saving file");
    fileName = QFileDialog::getSaveFileName(this,
                                QString::fromUtf8("Save file"),
                                QDir::currentPath(),
                                "Data Images (*.bin);;All files (*.*)");
    QFile file(fileName);
    if (!file.open(QIODevice::WriteOnly))
    {
        QMessageBox::about(this, "Error", "Error saving file!");
        return;
    }
    file.write(hexEdit->data());
    file.close();
}

void MainWindow::on_actionErase_triggered()
{
    startFlashJob(Erase);
}

void MainWindow::on_actionUndo_triggered()
{
    hexEdit->undo();
}

void MainWindow::on_actionRedo_triggered()
{
    hexEdit->redo();
}

void MainWindow::on_actionOpen_triggered()
{
    ui->statusBar->showMessage("Opening file");
    fileName = QFileDialog::getOpenFileName(this,
                                QString::fromUtf8("Open file"),
                                QDir::currentPath(),
                                "Data Images (*.bin);;All files (*.*)");
    ui->statusBar->showMessage("Current file: " + fileName);
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly))
    {

        return;
    }
    chipData = file.readAll();
    hexEdit->setData(chipData);
    file.close();
    ui->statusBar->showMessage("");
}

void MainWindow::on_actionWrite_triggered()
{
    startFlashJob(Write);
}

void MainWindow::on_actionRead_triggered()
{
    MainWindow::on_pushButton_clicked();
}

void MainWindow::on_actionExit_triggered()
{
    MainWindow::close();
}

void MainWindow::on_comboBox_man_currentIndexChanged(int index)
{
    int i, index2;
    QString txt="";
    if (max_rec > 0)
    {
       txt = ui->comboBox_man->currentText().toUtf8();
       ui->comboBox_name->clear();
       ui->comboBox_name->addItem("");
       for (i = 0; i<max_rec; i++)
       {
           //replacing items to combobox chip Name
           if (txt.compare(chips[i].chipManuf)==0)
           {
           index2 = ui->comboBox_name->findText(chips[i].chipName);
                    if ( index2 == -1 ) ui->comboBox_name->addItem(chips[i].chipName);
           }
       }
       ui->comboBox_name->setCurrentIndex(0);
       ui->comboBox_vcc->setCurrentIndex(0);
       ui->comboBox_page->setCurrentIndex(0);
       ui->comboBox_size->setCurrentIndex(0);
       ui->statusBar->showMessage("");
   }
   index = index + 0;
}

void MainWindow::on_comboBox_name_currentIndexChanged(const QString &arg1)
{
    int i, index;
    QString manName = ui->comboBox_man->currentText();
    if (arg1.compare("") !=0)
    {

       for (i = 0; i < max_rec; i++)
       {
           if ((manName.compare(chips[i].chipManuf)==0) && (arg1.compare(chips[i].chipName)==0))
           {
               index = ui->comboBox_size->findData(chips[i].chipSize);
               if ( index != -1 )
               { // -1 for not found
                  ui->comboBox_size->setCurrentIndex(index);
               }
               index = ui->comboBox_page->findData(chips[i].blockSize);
               if ( index != -1 )
               { // -1 for not found
                  ui->comboBox_page->setCurrentIndex(index);
               }
               index = ui->comboBox_vcc->findText(chips[i].chipVCC);
               if ( index != -1 )
               { // -1 for not found
                  ui->comboBox_vcc->setCurrentIndex(index);
               }
           }
       }

    }
}

void MainWindow::on_actionVerify_triggered()
{
    startFlashJob(Verify);
}

void MainWindow::on_pushButton_3_clicked()
{
    unsigned steps = 0;
    if (ui->checkBox->isChecked())
        steps |= Erase;
    if (ui->checkBox_2->isChecked())
        steps |= Write;
    if (ui->checkBox_3->isChecked())
        steps |= Verify;
    startFlashJob(steps);
}

void MainWindow::receiveAddr(QString addressData)
{
    uint32_t ee, blockEndAddr = 0;
    int e,t;
    QString endType;
    e = addressData.indexOf("-");
    t = addressData.length();
    blockStartAddr = 0;
    blockLen = 0;
    endType = addressData.mid(t - 1, 1);
    blockStartAddr = hexToInt(addressData.mid(0, e));
    if (endType.compare("*")==0)
    {
        blockEndAddr = hexToInt(addressData.mid(e + 1, t - e - 2));
        if (blockEndAddr < blockStartAddr)
        {
            QMessageBox::about(this, "Error", "The end address must be greater than the starting addres.");
            return;
        }
        blockLen = blockEndAddr - blockStartAddr;
    }
    else blockLen = hexToInt(addressData.mid(e + 1, t - e - 2));
    //qDebug() << blockStartAddr << " " << blockEndAddr << " " << blockLen;
    block.resize(static_cast<int>(blockLen));
    chipData = hexEdit->data();
    for (ee = 0; ee < blockLen; ee++)
    {
        block[ee] = chipData[ee + blockStartAddr];
    }
    ui->statusBar->showMessage("Saving block");
    fileName = QFileDialog::getSaveFileName(this,
                                QString::fromUtf8("Save block"),
                                QDir::currentPath(),
                                "Data Images (*.bin);;All files (*.*)");
    QFile file(fileName);
    if (!file.open(QIODevice::WriteOnly))
    {
        QMessageBox::about(this, "Error", "Error saving file!");
        return;
    }
    file.write(block);
    file.close();
}

void MainWindow::receiveAddr2(QString addressData)
{
    uint32_t ee;
    QString endType;
    blockStartAddr = 0;
    blockLen = 0;
    blockStartAddr = hexToInt(addressData);
    ui->statusBar->showMessage("Opening block");
    fileName = QFileDialog::getOpenFileName(this,
                                QString::fromUtf8("Open block"),
                                QDir::currentPath(),
                                "Data Images (*.bin);;All files (*.*)");
    ui->statusBar->showMessage("Current file: " + fileName);
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly))
    {

        return;
    }
    block = file.readAll();
    blockLen = static_cast<uint32_t>(block.size());
    chipData = hexEdit->data();
    if (blockStartAddr + blockLen > static_cast<uint32_t>(chipData.size()))
    {
        QMessageBox::about(this, "Error", "The end address out of image size!");
        return;
    }
    for (ee=0; ee < blockLen; ee++)
    {
        chipData[ee + blockStartAddr] = block[ee];
    }
    hexEdit->setData(chipData);
    file.close();
    ui->statusBar->showMessage("");
}

void MainWindow::on_actionSave_Part_triggered()
{
    DialogSP* savePartDialog = new DialogSP();
    savePartDialog->show();

    connect(savePartDialog, SIGNAL(sendAddr(QString)), this, SLOT(receiveAddr(QString)));
}

uint32_t MainWindow::hexToInt(QString str)
{
    unsigned char c;
    uint32_t len = static_cast<uint32_t>(str.length());
    QByteArray bstr = str.toLocal8Bit();
    if ((len > 0) && (len < 8))
    {
        uint32_t i, j = 1;
        uint32_t  addr = 0;
        for (i = len; i >0; i--)
        {
           c = static_cast<unsigned char>(bstr[i-1]);
           if ((c >= 0x30) && (c <=0x39)) addr =  addr + (c - 0x30) * j;
           if ((c >= 0x41) && (c <= 0x46)) addr = addr + (c - 0x37) * j;
           if ((c >= 0x61) && (c <= 0x66)) addr = addr + (c - 0x57) * j;
        j = j * 16;
        }
        return addr;
    }
    else return 0;
}

void MainWindow::on_actionLoad_Part_triggered()
{
    DialogRP* loadPartDialog = new DialogRP();
    loadPartDialog->show();

    connect(loadPartDialog, SIGNAL(sendAddr2(QString)), this, SLOT(receiveAddr2(QString)));
}

void MainWindow::on_actionFind_Replace_triggered()
{
    //DialogSP* savePartDialog = new DialogSP();
    //savePartDialog->show();
    SearchDialog* searchDialog = new SearchDialog(hexEdit);
    searchDialog->show();
}
void MainWindow::ch341StatusFlashing()
{
    if (statusCH341 == 0)
    {
        ui->eStatus->setText("Connected");
        ui->eStatus -> setStyleSheet("QLineEdit {border: 2px solid gray;border-radius: 5px;color:#000;background:#9f0;font-weight:600;border-style:inset;}");
    }
    else
    {
        ui->eStatus->setText("Not connected");
        ui->eStatus -> setStyleSheet("QLineEdit {border: 2px solid gray;border-radius: 5px;color:#fff;background:#f00;font-weight:600;border-style:inset;}");
    }
}
