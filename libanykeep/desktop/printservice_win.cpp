#include "printservice.h"

#include <QAbstractTextDocumentLayout>
#include <QCoreApplication>
#include <QImage>
#include <QPainter>
#include <QTextDocument>
#include <QWindow>
#include <algorithm>
#include <memory>
#include <iterator>

#include <windows.h>
#include <commdlg.h>

namespace AnyKeep {
namespace {

QString printError()
{
    return QCoreApplication::translate("PrintService", "The system printer could not print the note.");
}

struct PrintDialog {
    PRINTDLGEXW value {};
    ~PrintDialog()
    {
        if (value.hDC)
            DeleteDC(value.hDC);
        if (value.hDevMode)
            GlobalFree(value.hDevMode);
        if (value.hDevNames)
            GlobalFree(value.hDevNames);
    }
};

} // namespace

PrintOutcome printNativeDocument(QTextDocument &document, QWindow *parent)
{
    // Lay out a stable A4 document at logical 96 dpi. The chosen printer's
    // printable rectangle determines scaling, but not the advertised page count.
    constexpr QSize pageSize(794, 1123);
    std::unique_ptr<QTextDocument> pages(document.clone());
    pages->setDocumentMargin(38);
    pages->setPageSize(pageSize);
    const int count = qMax(1, pages->pageCount());

    PRINTPAGERANGE ranges[16] {};
    PrintDialog dialog;
    auto &pd = dialog.value;
    pd.lStructSize = sizeof(pd);
    pd.hwndOwner = parent ? reinterpret_cast<HWND>(parent->winId()) : GetActiveWindow();
    if (!pd.hwndOwner)
        return {PrintResult::Unavailable, {}};
    pd.Flags = PD_RETURNDC | PD_USEDEVMODECOPIESANDCOLLATE | PD_NOSELECTION | PD_NOCURRENTPAGE;
    pd.nMaxPageRanges = DWORD(std::size(ranges));
    pd.lpPageRanges = ranges;
    pd.nMinPage = 1;
    pd.nMaxPage = DWORD(count);
    pd.nCopies = 1;
    pd.nStartPage = START_PAGE_GENERAL;
    if (FAILED(PrintDlgExW(&pd)))
        return {PrintResult::Unavailable, {}};
    if (pd.dwResultAction != PD_RESULT_PRINT)
        return {PrintResult::Cancelled, {}};
    if (!pd.hDC)
        return {PrintResult::Failed, printError()};

    const int width = GetDeviceCaps(pd.hDC, HORZRES);
    const int height = GetDeviceCaps(pd.hDC, VERTRES);
    const int dpiX = GetDeviceCaps(pd.hDC, LOGPIXELSX);
    const int dpiY = GetDeviceCaps(pd.hDC, LOGPIXELSY);
    if (width <= 0 || height <= 0 || dpiX <= 0 || dpiY <= 0)
        return {PrintResult::Failed, printError()};

    const double physicalScale = qMin(double(width) / dpiX / pageSize.width(),
                                      double(height) / dpiY / pageSize.height());
    const int targetWidth = qMax(1, qRound(pageSize.width() * physicalScale * dpiX));
    const int targetHeight = qMax(1, qRound(pageSize.height() * physicalScale * dpiY));
    // Rasterize at up to 300 dpi, independently of extreme printer driver
    // resolutions. One page is retained in memory at a time.
    const double scale = qMin(300.0 / 96.0, double(qMax(dpiX, dpiY)) / 96.0);
    QImage image(qRound(pageSize.width() * scale), qRound(pageSize.height() * scale), QImage::Format_RGB32);
    if (image.isNull())
        return {PrintResult::Failed, printError()};
    BITMAPINFO bitmap {};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = image.width();
    bitmap.bmiHeader.biHeight = -image.height();
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;

    DOCINFOW info {};
    info.cbSize = sizeof(info);
    info.lpszDocName = L"AnyKeep note";
    if (StartDocW(pd.hDC, &info) <= 0)
        return {PrintResult::Failed, printError()};

    auto printPage = [&](int page) {
        image.fill(Qt::white);
        {
            QPainter painter(&image);
            painter.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
            painter.scale(scale, scale);
            const QRectF rect(0, page * pageSize.height(), pageSize.width(), pageSize.height());
            painter.translate(0, -rect.top());
            painter.setClipRect(rect);
            QAbstractTextDocumentLayout::PaintContext context;
            context.clip = rect;
            context.palette.setColor(QPalette::Text, Qt::black);
            pages->documentLayout()->draw(&painter, context);
        }
        if (StartPage(pd.hDC) <= 0)
            return false;
        SetStretchBltMode(pd.hDC, HALFTONE);
        const int drawn = StretchDIBits(pd.hDC, (width - targetWidth) / 2, (height - targetHeight) / 2,
                                       targetWidth, targetHeight, 0, 0, image.width(), image.height(), image.constBits(),
                                       &bitmap, DIB_RGB_COLORS, SRCCOPY);
        if (drawn == 0 || drawn == GDI_ERROR)
            return false;
        return EndPage(pd.hDC) > 0;
    };
    for (int page = 0; page < count; ++page) {
        if (pd.Flags & PD_PAGENUMS) {
            auto *end = ranges + qMin(pd.nPageRanges, pd.nMaxPageRanges);
            if (std::none_of(ranges, end, [page](const auto &r) {
                    return DWORD(page + 1) >= r.nFromPage && DWORD(page + 1) <= r.nToPage;
                }))
                continue;
        }
        if (!printPage(page)) {
            AbortDoc(pd.hDC);
            return {PrintResult::Failed, printError()};
        }
    }
    if (EndDoc(pd.hDC) <= 0)
        return {PrintResult::Failed, printError()};
    return {PrintResult::Completed, {}};
}

} // namespace AnyKeep
