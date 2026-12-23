namespace Singularity.Apps.Reader {

    [DBus (name = "dev.sinty.Collab.Pdf1")]
    public class PdfCollabBus : Object {
        private unowned ReaderApp app;

        public PdfCollabBus (ReaderApp app) {
            this.app = app;
        }

        public void receive (string title, string payload, string from) throws Error {
            throw new IOError.NOT_SUPPORTED ("documents are read together live");
        }

        public void join (string session, string title, string snapshot, string role, string from) throws Error {
            app.join_together (session, title, snapshot, role, from);
        }
    }
}
