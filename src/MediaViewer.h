#pragma once

#include "FileViewer.h"

#include <QList>
#include <QPointer>

class QAudioDecoder;
class QAudioOutput;
class QComboBox;
class QLabel;
class QMediaPlayer;
class QSlider;
class QTimer;
class QToolButton;
class QVideoWidget;
class WaveformWidget;

// Reproductor de vídeo o audio (Qt Multimedia, con FFmpeg en Windows).
// Controles: reproducir/pausa, barra de avance, tiempo, velocidad, repetir, volumen y silencio;
// en vídeo, pantalla completa. En audio: carátula, título/artista/álbum y forma de onda.
// Teclas: Espacio, ←/→ (5 s), ↑/↓ (volumen), M (silencio), L (repetir), F/F11 (pantalla completa).
// Sigue sonando al cambiar de pestaña; se detiene al cerrarla. Solo suena uno a la vez.
class MediaViewer : public FileViewer
{
    Q_OBJECT
public:
    MediaViewer(bool video, QWidget *parent = nullptr);
    ~MediaViewer() override;

    bool load(const QString &path, QString *error) override;

protected:
    void keyPressEvent(QKeyEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void togglePlay();
    void seekBy(qint64 ms);
    void setVolumePercent(int percent);
    void toggleMute();
    void toggleFullScreen();
    void updatePlayButton();
    void updateTime();
    void updateMetaData();
    void updateSummary();
    void startWaveform();

    bool m_isVideo;
    QString m_path;
    QMediaPlayer *m_player;
    QAudioOutput *m_audio;
    QVideoWidget *m_video = nullptr;

    // Página de audio
    QLabel *m_cover = nullptr;
    QLabel *m_title = nullptr;
    QLabel *m_subtitle = nullptr;
    WaveformWidget *m_wave = nullptr;
    QAudioDecoder *m_decoder = nullptr;
    QTimer *m_waveTimer = nullptr;

    QLabel *m_message;
    QToolButton *m_playButton;
    QToolButton *m_loopButton;
    QToolButton *m_muteButton;
    QToolButton *m_fullButton = nullptr;
    QSlider *m_seek;
    QSlider *m_volume;
    QLabel *m_time;
    QComboBox *m_speed;
    bool m_userSeeking = false;
    QString m_codecInfo;

    static QPointer<MediaViewer> s_playing;   // el que suena ahora
};
